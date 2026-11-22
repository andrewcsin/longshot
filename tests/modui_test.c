/* Script mods' UI, the host's side (host/modapi/ui.c), with no game and no script: tests/test_modui.py builds it with
   host/mod_json.c and MODUI_NO_JS (the script's side, commit() and onEvents(), needs a QuickJS context: tests/test_modrt.py's
   runtime). Mods are ModRt records made here, in load order in modrt_running; a fault is counted, not acted on.

   Checked: nothing exists before the first commit (gate 5); a batch applied and its snapshot; the snapshot published is never
   changed by a later commit, and the handoff gives back the same snapshot until a newer one; each refusal (an unknown element
   or prop, a prop of another element, a bad value, CSS, World, an id used again before the ack, a cycle, a leaf parent, a Tab
   outside Tabs, text on a non-Text, every cap: text, props, depth, nodes, ops, windows, HUD roots, the settings page) is a
   fault and changes nothing, even after ops of the same batch were applied; set merges and null takes a prop off; slots
   filled by other mods in load order (and again in a new order), a duplicate slot name refused; HUD roots in load order with
   their region, anchor and margin; events delivered to the owning mod's sink in order, a window the player closed hidden at
   once and opened again by a mount, events past the queue's size dropped; a debug page (ui.settings's, one a mod) listed
   closed with no tree, opened and closed by the player's events (one notice each, nothing from it while closed), drawn
   open as a fullscreen window with the focus; a mod gone takes its roots out of other mods'
   slots; a stopped mod's commit is refused without a fault.

   Then the images, icons and canvases (with host/modapi/ui_images.c and host/png_decode.c, its decoding thread real): an
   Image's src made one image for every node naming it, loading in the first snapshot and ready (its pixels) after the
   thread decoded it; a missing file, a side past 2048, an image past 4 MiB decoded and a mod past 16 MiB failed, not
   refused; a src outside the folder or not a PNG refused, and a 65th file; an icon by name, an unknown one refused; a
   Canvas's draw list with every command, kept by a snapshot after a newer list replaced it; every refusal of a list (its
   form, a number or colour out of range, a clip not closed or too deep, a path, a text, 10,000 commands a canvas and
   20,000 a mod's); a reset that sends the mod's canvases again counts them once. argv[1]: a folder of PNGs
   (tests/test_modui.py makes them). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modapi/modrt_internal.h"
#include "modapi/ui.h"
#include "modapi/ui_images.h"

static int faults;
static char last_fault[512];
void modrt_fault(ModRt *m, const char *where, const char *what) {
    (void)m;
    faults++;
    snprintf(last_fault, sizeof last_fault, "%s: %s", where, what);
}
/* (the host's log: the last "mods: world:" line kept, and how many were said) */
static char world_said[512];
static int world_lines;
void hos_log_at(int level, const char *fmt, ...) {
    (void)level;
    char line[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    if (!strncmp(line, "mods: world: ", 13)) snprintf(world_said, sizeof world_said, "%s", line), world_lines++;
}
static int64_t now_ns;
int64_t hos_now_ns(void) { return now_ns; }
ModRt **modrt_running;
int modrt_nrunning;

/* (camera.c's projection and actors.c's positions, as a test's: a camera at the origin looking along -z, a point x m
   across at 10 m deep at fx 0.5 + x / 20, y up at fy 0.5 - y / 20; actors by slot, generation 1) */
static int view_on = 1;
int modrt_camera_project(const double w[3], ModRtProjected *out) {
    memset(out, 0, sizeof *out);
    if (!view_on) return 0;
    out->depth = -w[2], out->distance = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    out->in_front = out->depth > MODRT_PROJECT_NEAR;
    out->fx = 0.5 + w[0] / 20, out->fy = 0.5 - w[1] / 20;
    out->x = out->fx * 1920, out->y = out->fy * 1080;
    out->on_screen = out->in_front && out->fx >= 0 && out->fx <= 1 && out->fy >= 0 && out->fy <= 1;
    return 1;
}
/* (services_input.c's: whether the game shows its own HUD, and how often it was asked) */
static int game_hud_on = 1, game_hud_asked;
int modrt_game_hud_shown(void) { return game_hud_asked++, game_hud_on; }
const char *modrt_camera_view_said(void) { return view_on ? "the test's" : "none in the test"; }
static double actor_at[8][3];
static int actor_live[8];
int modrt_actor_position(uint32_t id, uint32_t generation, double out[3]) {
    if (id >= 8 || generation != 1 || !actor_live[id]) return 0;
    memcpy(out, actor_at[id], sizeof actor_at[id]);
    return 1;
}
static const MkwVkUiSurface *world_of(const MkwVkUiSnapshot *s, int k) {
    for (uint32_t i = 0; i < s->nsurfaces; i++)
        if (s->surfaces[i].kind == MKWVK_UI_SURFACE_WORLD && !k--) return &s->surfaces[i];
    return NULL;
}

/* (host/modapi/loader.c's, which reads a module or an image of a mod's folder: here a plain read, the path checked by ui.c) */
char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "rb");
    if (!f) return snprintf(why, why_cap, "%s: no such file in the mod's folder", rel), NULL;
    char *buf = (char *)malloc(max + 1);
    const size_t n = fread(buf, 1, max + 1, f);
    fclose(f);
    if (n > max) return free(buf), snprintf(why, why_cap, "%s: larger than %zu bytes", rel, max), NULL;
    *len = n;
    return buf;
}

#define CHECK(x)                                                                                                            \
    do {                                                                                                                    \
        if (!(x)) {                                                                                                         \
            fprintf(stderr, "FAIL:%d %s (last fault: %s)\n", __LINE__, #x, last_fault);                                     \
            return 1;                                                                                                       \
        }                                                                                                                   \
    } while (0)

static ModRt *mod(const char *id) {
    ModRt *m = (ModRt *)calloc(1, sizeof *m);
    m->id = strdup(id);
    /* (the surfaces' permissions: a mod here may mount on all of them; one test takes them away) */
    m->granted = 1u << LSAPI_PERM_UI_HUD | 1u << LSAPI_PERM_UI_WINDOW | 1u << LSAPI_PERM_UI_SETTINGS;
    return m;
}

static int commit(ModRt *m, const char *json) {
    char why[512];
    return modui_commit_json(m, json, strlen(json), why, sizeof why);
}

/* A refused batch: 0, and one more fault */
static int refused(ModRt *m, const char *json) {
    const int before = faults;
    return !commit(m, json) && faults == before + 1;
}

static const MkwVkUiSnapshot *frame(void) {
    modui_frame_end();
    return modui_host_snapshot();
}

static const MkwVkUiNode *by_id(const MkwVkUiSnapshot *s, const char *mod_id, uint32_t id) {
    for (uint32_t i = 0; i < s->nnodes; i++)
        if (s->nodes[i].id == id && !strcmp(s->mods[s->nodes[i].mod].id, mod_id)) return &s->nodes[i];
    return NULL;
}
static int index_of(const MkwVkUiSnapshot *s, const MkwVkUiNode *n) { return (int)(n - s->nodes); }
static int surfaces(const MkwVkUiSnapshot *s, int kind) {
    int k = 0;
    for (uint32_t i = 0; i < s->nsurfaces; i++) k += s->surfaces[i].kind == kind;
    return k;
}
static uint32_t serial_of(const MkwVkUiSnapshot *s, const char *mod_id) {
    for (uint32_t i = 0; i < s->nmods; i++)
        if (!strcmp(s->mods[i].id, mod_id)) return s->mods[i].serial;
    return 0;
}

/* A batch built by repeating an op: fmt with %d, n times, from id first */
static char *repeat(const char *fmt, int first, int n) {
    size_t cap = (size_t)n * (strlen(fmt) + 24) + 8, o = 0;
    char *b = (char *)malloc(cap);
    b[o++] = '[';
    for (int i = 0; i < n; i++) o += (size_t)snprintf(b + o, cap - o, "%s", i ? "," : ""), o += (size_t)snprintf(b + o, cap - o, fmt, first + i);
    b[o++] = ']', b[o] = 0;
    return b;
}

static ModUiEvent got[512];
static char got_text[512][64];
static int ngot, sink_calls;
static void sink(ModRt *m, const ModUiEvent *evs, int n, void *user) {
    (void)m, (void)user;
    sink_calls++;
    for (int i = 0; i < n && ngot < 512; i++) {
        got[ngot] = evs[i];
        snprintf(got_text[ngot], sizeof got_text[ngot], "%.*s", (int)evs[i].text_len, evs[i].text ? evs[i].text : "");
        ngot++;
    }
}

static const char *pngs = ".";   /* (argv[1]) */

/* The node of a mod's in the snapshot, by id: its draw list's command k */
static const MkwVkUiDrawCmd *cmd_of(const MkwVkUiSnapshot *s, const char *mod_id, uint32_t id, uint32_t k) {
    const MkwVkUiNode *n = by_id(s, mod_id, id);
    return n && n->draw && k < n->draw->ncmds ? &n->draw->cmds[k] : NULL;
}

static int images_and_canvases(void) {
    ModRt *g = mod("g");
    g->root = strdup(pngs);
    ModRt *run[1] = {g};
    ModRt **was = modrt_running;
    const int nwas = modrt_nrunning;
    modrt_running = run, modrt_nrunning = 1;

    /* ---- an Image: one image for every node that names its file, loading, then ready ---- */
    CHECK(commit(g, "[[\"create\",1,\"Hud\",{}],[\"create\",2,\"Image\",{\"src\":\"img/ok.png\",\"fit\":\"cover\","
                    "\"tint\":\"#80ff80\"}],[\"create\",3,\"Image\",{\"src\":\"img/ok.png\"}],[\"create\",4,\"Icon\","
                    "{\"name\":\"map-pin\",\"color\":\"accent\"}],[\"insert\",1,2,0],[\"insert\",1,3,0],[\"insert\",1,4,0],"
                    "[\"mount\",1,\"hud\",{}]]"));
    const MkwVkUiSnapshot *s = frame();
    const MkwVkUiNode *i2 = by_id(s, "g", 2), *i3 = by_id(s, "g", 3), *ic = by_id(s, "g", 4);
    CHECK(s->nimages == 1 && i2->image == 0 && i3->image == 0 && i2->fit == MKWVK_UI_FIT_COVER && i3->fit == MKWVK_UI_FIT_CONTAIN);
    CHECK(i2->color == MKWVK_UI_COLOR_RGB && i2->rgb == 0x80ff80 && !strcmp(i2->src, "img/ok.png"));
    CHECK(s->images[0].state == MKWVK_UI_IMAGE_LOADING && !s->images[0].rgba);   /* (queued at that frame's end) */
    CHECK(ic->icon == MKWVK_UI_ICON_MAP_PIN && ic->image == -1 && !ic->draw);
    modui_images_settle();
    s = frame();
    CHECK(s->nimages == 1 && s->images[0].state == MKWVK_UI_IMAGE_READY && s->images[0].w == 3 && s->images[0].h == 2);
    CHECK(s->images[0].rgba[0] == 255 && s->images[0].rgba[1] == 0 && s->images[0].rgba[3] == 255);   /* (its first pixel red) */
    CHECK(s->images[0].rgba[4 * 5 + 2] == 255);                                                       /* (its last blue) */
    const uint32_t ok_id = s->images[0].id;

    /* refused: a src outside the folder, not a PNG, empty, an unknown icon; a 65th file */
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"src\":\"../x.png\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"src\":\"/abs.png\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"src\":\"img/x.jpg\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"src\":\"img\\\\x.png\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"src\":\"\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Icon\",{\"name\":\"smiley\"}]]") && strstr(last_fault, "not \"smiley\""));
    CHECK(refused(g, "[[\"create\",9,\"Image\",{\"fit\":\"stretch\"}]]"));
    CHECK(refused(g, "[[\"create\",9,\"Icon\",{\"src\":\"img/ok.png\"}]]"));   /* (an Icon has no src) */
    {
        size_t cap = 65 * 80 + 8, o = 0;
        char *b = (char *)malloc(cap);
        b[o++] = '[';
        for (int k = 0; k < 64; k++)   /* (63 new files and the one held: 64; one more refused) */
            o += (size_t)snprintf(b + o, cap - o, "%s[\"create\",%d,\"Image\",{\"src\":\"many/%d.png\"}]", k ? "," : "", 100 + k, k);
        b[o++] = ']', b[o] = 0;
        CHECK(refused(g, b) && strstr(last_fault, "64 image files"));
        free(b);
    }

    /* failed, not refused: a missing file, a side past 2048, past 4 MiB decoded, and the mod's 16 MiB */
    CHECK(commit(g, "[[\"create\",10,\"Image\",{\"src\":\"img/missing.png\"}],[\"create\",11,\"Image\",{\"src\":\"img/wide.png\"}],"
                    "[\"create\",12,\"Image\",{\"src\":\"img/big.png\"}],[\"create\",13,\"Image\",{\"src\":\"img/m0.png\"}],"
                    "[\"create\",14,\"Image\",{\"src\":\"img/m1.png\"}],[\"create\",15,\"Image\",{\"src\":\"img/m2.png\"}],"
                    "[\"create\",16,\"Image\",{\"src\":\"img/m3.png\"}],[\"create\",17,\"Image\",{\"src\":\"img/m4.png\"}],"
                    "[\"insert\",1,10,0],[\"insert\",1,11,0],[\"insert\",1,12,0],[\"insert\",1,13,0],[\"insert\",1,14,0],"
                    "[\"insert\",1,15,0],[\"insert\",1,16,0],[\"insert\",1,17,0]]"));
    frame();
    modui_images_settle();
    s = frame();
    const MkwVkUiImage *im = s->images;
    CHECK(im[by_id(s, "g", 10)->image].state == MKWVK_UI_IMAGE_FAILED);
    CHECK(im[by_id(s, "g", 11)->image].state == MKWVK_UI_IMAGE_FAILED);
    CHECK(im[by_id(s, "g", 12)->image].state == MKWVK_UI_IMAGE_FAILED);
    int ready = 0, failed = 0;
    for (uint32_t k = 13; k <= 17; k++) {   /* (five of 4 MiB each beside ok.png's 24 bytes: three fit in 16 MiB) */
        const MkwVkUiImage *x = &im[by_id(s, "g", k)->image];
        ready += x->state == MKWVK_UI_IMAGE_READY, failed += x->state == MKWVK_UI_IMAGE_FAILED;
        if (x->state == MKWVK_UI_IMAGE_READY) CHECK(x->w == 1024 && x->h == 1024);
    }
    CHECK(ready == 3 && failed == 2);
    /* a removed one lets go of its bytes: the image is shown no more */
    CHECK(commit(g, "[[\"remove\",13],[\"remove\",14],[\"remove\",15],[\"remove\",16],[\"remove\",17],[\"remove\",10],"
                    "[\"remove\",11],[\"remove\",12]]"));
    s = frame();
    CHECK(s->nimages == 1 && s->images[0].id == ok_id);

    /* ---- a Canvas's draw list ---- */
    CHECK(commit(g, "[[\"create\",20,\"Canvas\",{\"width\":200,\"height\":100}],[\"insert\",1,20,0],[\"draw\",20,["
                    "[\"rect\",1,2,30,40,\"accent\",null,2,4],[\"line\",0,0,10,10,\"#ff000080\",3],"
                    "[\"circle\",50,50,8,null,\"ink\",1.5],[\"path\",[0,0,10,0,10,10],\"muted\",\"#123456\",2,true],"
                    "[\"clip\",0,0,100,50],[\"text\",5,6,\"caf\u00e9\",\"danger\",21,\"center\",true],"
                    "[\"image\",\"img/ok.png\",10,10,16,16,null,\"contain\"],[\"unclip\"]]]]"));
    s = frame();
    const MkwVkUiNode *cv = by_id(s, "g", 20);
    CHECK(cv && cv->draw && cv->draw->ncmds == 8 && cv->draw->npoints == 3 && cv->draw->ntext == 5);
    const MkwVkUiDrawCmd *c0 = cmd_of(s, "g", 20, 0), *c1 = cmd_of(s, "g", 20, 1), *c2 = cmd_of(s, "g", 20, 2);
    const MkwVkUiDrawCmd *c3 = cmd_of(s, "g", 20, 3), *c5 = cmd_of(s, "g", 20, 5), *c6 = cmd_of(s, "g", 20, 6);
    CHECK(c0->op == MKWVK_UI_DRAW_RECT && c0->x == 1 && c0->h == 40 && c0->fill == MKWVK_UI_COLOR_ACCENT &&
          c0->stroke == MKWVK_UI_DRAW_NONE && c0->line == 2 && c0->radius == 4);
    CHECK(c1->op == MKWVK_UI_DRAW_LINE && c1->w == 10 && c1->fill == MKWVK_UI_COLOR_RGB && c1->fill_rgba == 0xff000080u);
    CHECK(c2->op == MKWVK_UI_DRAW_CIRCLE && c2->w == 8 && c2->fill == MKWVK_UI_DRAW_NONE && c2->stroke == MKWVK_UI_COLOR_INK);
    CHECK(c3->op == MKWVK_UI_DRAW_PATH && c3->count == 3 && c3->closed && c3->stroke_rgba == 0x123456ffu &&
          cv->draw->points[2 * c3->first + 3] == 0 && cv->draw->points[2 * c3->first + 4] == 10);
    CHECK(c5->op == MKWVK_UI_DRAW_TEXT && c5->count == 5 && !memcmp(cv->draw->text + c5->first, "caf\xc3\xa9", 5) &&
          c5->align == 1 && c5->bold && c5->line == 21);
    CHECK(c6->op == MKWVK_UI_DRAW_IMAGE && c6->image == ok_id && s->nimages == 1);
    /* the snapshot held keeps its list when a newer one replaces it */
    const MkwVkUiSnapshot *held = s;
    CHECK(commit(g, "[[\"draw\",20,[[\"circle\",1,1,1,null,null,0]]]]"));
    CHECK(held->nodes[index_of(held, cv)].draw->ncmds == 8 && cmd_of(held, "g", 20, 0)->radius == 4);
    s = frame();
    CHECK(by_id(s, "g", 20)->draw->ncmds == 1);
    CHECK(commit(g, "[[\"draw\",20,[]]]"));   /* (nothing to draw) */
    s = frame();
    CHECK(!by_id(s, "g", 20)->draw);

    /* refused, whole: each rule of a list */
    CHECK(refused(g, "[[\"draw\",1,[]]]"));                                         /* (a Hud draws nothing) */
    CHECK(refused(g, "[[\"draw\",20,{}]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"square\",0,0,1]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"rect\",0,0,1,1]]]]") && strstr(last_fault, "[\"rect\", x, y, w, h"));
    CHECK(refused(g, "[[\"draw\",20,[[\"rect\",0,0,-1,1,null,null,0,0]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"rect\",20000,0,1,1,null,null,0,0]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"line\",0,0,1,1,\"red\",1]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"line\",0,0,1,1,\"#12345\",1]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"line\",0,0,1,1,null,65]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"unclip\"]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"path\",[0,0,1],null,null,1,false]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"path\",[0,0,1,1],null,null,1,1]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"text\",0,0,\"x\",null,7,\"start\",false]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"text\",0,0,\"x\",null,20,\"left\",false]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"image\",\"../up.png\",0,0,1,1,null,\"contain\"]]]]"));
    CHECK(refused(g, "[[\"draw\",20,[[\"image\",\"img/ok.png\",0,0,1,1,null,\"zoom\"]]]]"));
    {
        char *deep = repeat("[\"clip\",0,0,%d,1]", 1, 17);   /* (17 clips inside each other) */
        char b[2048];
        snprintf(b, sizeof b, "[[\"draw\",20,%s]]", deep);
        CHECK(refused(g, b) && strstr(last_fault, "16 deep"));
        free(deep);
        char *text = (char *)malloc(1100 + 64);
        memset(text, 'a', 1025);
        text[1025] = 0;
        char *t = (char *)malloc(1200);
        snprintf(t, 1200, "[[\"draw\",20,[[\"text\",0,0,\"%s\",null,20,\"start\",false]]]]", text);
        CHECK(refused(g, t));
        free(text), free(t);
    }
    /* 10,000 commands a canvas; 20,000 a mod's canvases together, its live ones (a reset sending them again counts once) */
    {
        char *k10 = repeat("[\"line\",0,0,%d,1,null,1]", 0, 10000), *k1 = repeat("[\"line\",0,0,%d,1,null,1]", 0, 10001);
        const size_t cap = strlen(k10) * 2 + strlen(k1) + 4096;
        char *b = (char *)malloc(cap);
        snprintf(b, cap, "[[\"draw\",20,%s]]", k1);
        CHECK(refused(g, b) && strstr(last_fault, "10000 commands"));
        snprintf(b, cap, "[[\"create\",21,\"Canvas\",{}],[\"create\",22,\"Canvas\",{}],[\"insert\",1,21,0],[\"insert\",1,22,0],"
                         "[\"draw\",20,%s],[\"draw\",21,%s]]", k10, k10);
        CHECK(commit(g, b));
        CHECK(refused(g, "[[\"draw\",22,[[\"line\",0,0,1,1,null,1]]]]") && strstr(last_fault, "20001 commands"));
        snprintf(b, cap, "[[\"reset\"],[\"create\",40,\"Hud\",{}],[\"create\",41,\"Canvas\",{}],[\"create\",42,\"Canvas\",{}],"
                         "[\"insert\",40,41,0],[\"insert\",40,42,0],[\"mount\",40,\"hud\",{}],[\"draw\",41,%s],[\"draw\",42,%s]]",
                 k10, k10);
        CHECK(commit(g, b));   /* (the reset's removed canvases no longer count) */
        free(k10), free(k1), free(b);
        s = frame();
        CHECK(by_id(s, "g", 41)->draw->ncmds == 10000 && by_id(s, "g", 42)->draw->ncmds == 10000 && !by_id(s, "g", 20));
    }

    /* ---- the mod gone: its images and lists outlive it in the snapshot the renderer holds ---- */
    CHECK(commit(g, "[[\"create\",30,\"Image\",{\"src\":\"img/ok.png\"}],[\"insert\",40,30,0]]"));
    s = frame();
    modui_images_settle();
    s = frame();
    CHECK(s->images[by_id(s, "g", 30)->image].state == MKWVK_UI_IMAGE_READY);
    modui_mod_gone(g);
    CHECK(s->images[by_id(s, "g", 30)->image].rgba[0] == 255 && by_id(s, "g", 41)->draw->ncmds == 10000);
    modrt_nrunning = 0;
    s = frame();
    CHECK(!s || s->nsurfaces == 0);
    modrt_running = was, modrt_nrunning = nwas;
    return 0;
}

/* (6) a window's place, resizing and fullscreen, and the move, resize and pointer events */
static int windows_and_pointers(void) {
    ModRt *w = mod("w");
    ModRt *run[1] = {w};
    ModRt **was = modrt_running;
    const int nwas = modrt_nrunning;
    modrt_running = run, modrt_nrunning = 1;
    CHECK(commit(w, "[[\"create\",1,\"Window\",{\"id\":\"insp\",\"x\":300,\"y\":40,\"resizable\":true,\"onMove\":true,"
                    "\"onResize\":true,\"width\":900,\"height\":600}],[\"create\",2,\"Canvas\",{\"width\":400,\"height\":200,"
                    "\"onPointer\":true}],[\"insert\",1,2,0],[\"mount\",1,\"window\",{\"id\":\"insp\"}],"
                    "[\"create\",3,\"Window\",{\"id\":\"plain\",\"fullscreen\":true,\"width\":500}],[\"mount\",3,\"window\",{\"id\":\"plain\"}]]"));
    const MkwVkUiSnapshot *s = frame();
    CHECK(s && s->version == MKWVK_UI_SNAPSHOT_VERSION && surfaces(s, MKWVK_UI_SURFACE_WINDOW) == 2);
    const MkwVkUiSurface *a = NULL, *b = NULL;
    for (uint32_t i = 0; i < s->nsurfaces; i++)
        if (s->surfaces[i].kind == MKWVK_UI_SURFACE_WINDOW) {
            if (!strcmp(s->surfaces[i].key, "insp")) a = &s->surfaces[i];
            else b = &s->surfaces[i];
        }
    CHECK(a && b && a->placed == (MKWVK_UI_PLACED_X | MKWVK_UI_PLACED_Y) && a->x == 300 && a->y == 40 && a->resizable);
    CHECK(!b->placed && !b->resizable && b->x == 0 && b->y == 0);   /* (the renderer's cascade place) */
    CHECK(b->fullscreen && !a->fullscreen);   /* (the whole screen: the renderer's, its width prop not sent) */
    CHECK(!(s->nodes[b->root].flags & MKWVK_UI_FLAG_HAS_WIDTH) && (s->nodes[a->root].flags & MKWVK_UI_FLAG_HAS_WIDTH));
    const MkwVkUiNode *root = &s->nodes[a->root], *cv = by_id(s, "w", 2);
    CHECK((root->events & MKWVK_UI_WANT_MOVE) && (root->events & MKWVK_UI_WANT_RESIZE) && (cv->events & MKWVK_UI_WANT_POINTER));
    CHECK(commit(w, "[[\"set\",1,{\"x\":null}]]"));   /* (one taken off: the other kept) */
    s = frame();
    for (uint32_t i = 0; i < s->nsurfaces; i++)
        if (s->surfaces[i].key && !strcmp(s->surfaces[i].key, "insp")) CHECK(s->surfaces[i].placed == MKWVK_UI_PLACED_Y);
    CHECK(refused(w, "[[\"set\",1,{\"x\":-5}]]"));
    CHECK(refused(w, "[[\"set\",1,{\"x\":9000}]]"));
    CHECK(refused(w, "[[\"set\",1,{\"resizable\":1}]]"));
    CHECK(refused(w, "[[\"set\",1,{\"fullscreen\":\"yes\"}]]"));
    CHECK(refused(w, "[[\"create\",9,\"Column\",{\"fullscreen\":true}]]"));
    CHECK(refused(w, "[[\"create\",9,\"Hud\",{\"x\":1}]]"));
    CHECK(refused(w, "[[\"create\",9,\"Text\",{\"onPointer\":true}]]"));
    CHECK(refused(w, "[[\"create\",9,\"Canvas\",{\"onMove\":true}]]"));

    /* the events: a move as { x, y }, a resize as a size, a pointer as { x, y, kind }; only the last move of a frame per
       Canvas, a down or up between keeping the move before it; a pointer of no kind of the four, or a pointer value on
       another event, dropped */
    ngot = 0, sink_calls = 0;
    modrt_ui_set_event_sink(w, sink, NULL);
    const uint32_t sw = serial_of(s, "w");
    MkwVkUiEvent e;
    memset(&e, 0, sizeof e);
    e.mod = sw, e.node = 1, e.kind = MKWVK_UI_EVENT_MOVE, e.value_kind = MKWVK_UI_VALUE_POINT, e.a = 320, e.b = 60;
    modui_host_post(&e);
    e.kind = MKWVK_UI_EVENT_RESIZE, e.value_kind = MKWVK_UI_VALUE_SIZE, e.a = 1000, e.b = 700;
    modui_host_post(&e);
    const struct { const char *kind; double x; } ptrs[] = {{"move", 1}, {"move", 2}, {"down", 2}, {"move", 3}, {"move", 4},
                                                           {"up", 4}, {"wave", 5}, {"leave", 6}};
    for (size_t i = 0; i < sizeof ptrs / sizeof *ptrs; i++) {
        e.node = 2, e.kind = MKWVK_UI_EVENT_POINTER, e.value_kind = MKWVK_UI_VALUE_POINTER, e.a = ptrs[i].x, e.b = 7;
        e.text = ptrs[i].kind, e.text_len = (uint32_t)strlen(ptrs[i].kind);
        modui_host_post(&e);
    }
    e.kind = MKWVK_UI_EVENT_PRESS;   /* (a pointer value on a press: not a pointer event, dropped) */
    modui_host_post(&e);
    e.text = NULL, e.text_len = 0;
    modui_frame_begin();
    CHECK(sink_calls == 1 && ngot == 7);
    CHECK(got[0].kind == MKWVK_UI_EVENT_MOVE && got[0].value_kind == MKWVK_UI_VALUE_POINT && got[0].a == 320 && got[0].b == 60 &&
          !strcmp(modui_event_name(got[0].kind), "move"));
    CHECK(got[1].kind == MKWVK_UI_EVENT_RESIZE && got[1].a == 1000 && got[1].b == 700 && !strcmp(modui_event_name(got[1].kind), "resize"));
    const char *want[] = {"move", "down", "move", "up", "leave"};
    const double at[] = {2, 2, 4, 4, 6};
    for (int i = 0; i < 5; i++)
        CHECK(got[2 + i].kind == MKWVK_UI_EVENT_POINTER && got[2 + i].value_kind == MKWVK_UI_VALUE_POINTER &&
              !strcmp(got_text[2 + i], want[i]) && got[2 + i].a == at[i] && got[2 + i].b == 7);
    CHECK(!strcmp(modui_event_name(MKWVK_UI_EVENT_POINTER), "pointer"));
    modui_mod_gone(w);
    modrt_nrunning = 0;
    frame();
    modrt_running = was, modrt_nrunning = nwas;
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1) pngs = argv[1];
    /* ---- gate 5: nothing before the first commit ---- */
    CHECK(modui_host_snapshot() == NULL);
    modui_frame_begin();
    modui_frame_end();
    CHECK(modui_host_snapshot() == NULL);

    ModRt *a = mod("a"), *b = mod("b"), *c = mod("c");
    /* (their manifests' names: a's and c's the same, b's none, so b is its id) */
    static ModManifest man_a, man_c;
    man_a.name = (char *)"Alpha", man_c.name = (char *)"Alpha";
    a->man = &man_a, c->man = &man_c;
    ModRt *run[3] = {a, b, c};
    modrt_running = run, modrt_nrunning = 3;

    /* ---- a batch, and its snapshot ---- */
    CHECK(commit(a, "[[\"create\",1,\"Window\",{\"title\":\"Hi\",\"width\":600,\"onClose\":true}],"
                    "[\"create\",2,\"Column\",{\"gap\":8,\"padding\":[4,6]}],[\"create\",3,\"Text\",null],[\"text\",3,\"hello\"],"
                    "[\"insert\",1,2,0],[\"insert\",2,3,0],[\"mount\",1,\"window\",{\"id\":\"main\"}]]"));
    CHECK(faults == 0);
    const MkwVkUiSnapshot *s1 = frame();
    CHECK(s1 && s1->version == MKWVK_UI_SNAPSHOT_VERSION && s1->nsurfaces == 1 && s1->nmods == 1);
    CHECK(!strcmp(s1->mods[0].id, "a") && !strcmp(s1->mods[0].name, "Alpha"));   /* (its name for the title bar, not its id) */
    CHECK(s1->surfaces[0].kind == MKWVK_UI_SURFACE_WINDOW && !strcmp(s1->surfaces[0].key, "main") &&
          !strcmp(s1->surfaces[0].title, "Hi") && !s1->surfaces[0].focus);   /* (no focus unless asked) */
    const MkwVkUiNode *w = &s1->nodes[s1->surfaces[0].root];
    CHECK(w->type == MKWVK_UI_WINDOW && w->id == 1 && (w->flags & MKWVK_UI_FLAG_HAS_WIDTH) && w->width == 600 &&
          (w->events & MKWVK_UI_WANT_CLOSE) && w->parent == -1);
    const MkwVkUiNode *col = &s1->nodes[w->first];
    CHECK(col->type == MKWVK_UI_COLUMN && col->gap == 8 && (col->flags & MKWVK_UI_FLAG_HAS_GAP) && col->padding[0] == 4 &&
          col->padding[1] == 6 && col->padding[2] == 4 && col->padding[3] == 6 && col->next == -1);
    const MkwVkUiNode *t = &s1->nodes[col->first];
    CHECK(t->type == MKWVK_UI_TEXT && t->text_len == 5 && !strcmp(t->text, "hello") && t->parent == index_of(s1, col));
    CHECK(modui_host_snapshot() == s1);   /* (nothing newer: the same one) */

    /* ---- the snapshot is never the tree being edited ---- */
    CHECK(commit(a, "[[\"text\",3,\"changed\"]]"));
    CHECK(!strcmp(by_id(s1, "a", 3)->text, "hello"));
    CHECK(modui_host_snapshot() == s1);   /* (not published before the frame's end) */
    const MkwVkUiSnapshot *s2 = frame();
    CHECK(s2 && s2 != s1 && s2->serial > s1->serial && !strcmp(by_id(s2, "a", 3)->text, "changed"));
    CHECK(frame() == s2);   /* (nothing changed: no new snapshot) */

    /* ---- (9) a Text's textAlign: its lines across its box; set, then taken off (the start again) ---- */
    CHECK(commit(a, "[[\"set\",3,{\"textAlign\":\"end\",\"wrap\":false}]]"));
    const MkwVkUiNode *aligned = by_id(frame(), "a", 3);
    CHECK(aligned->text_align == MKWVK_UI_ALIGN_END && (aligned->flags & MKWVK_UI_FLAG_HAS_WRAP) &&
          !(aligned->flags & MKWVK_UI_FLAG_WRAP));
    CHECK(commit(a, "[[\"set\",3,{\"textAlign\":\"center\"}]]"));
    CHECK(by_id(frame(), "a", 3)->text_align == MKWVK_UI_ALIGN_CENTER);
    CHECK(commit(a, "[[\"set\",3,{\"textAlign\":null,\"wrap\":null}]]"));
    CHECK(by_id(frame(), "a", 3)->text_align == MKWVK_UI_ALIGN_DEFAULT);

    /* ---- a Scroll's or a List's follow: "end" keeps it at its end (MKWVK_UI_FLAG_FOLLOW_END); "none", or taken off, not ---- */
    CHECK(commit(a, "[[\"create\",40,\"List\",{\"follow\":\"end\"}],[\"insert\",2,40,0],"
                    "[\"create\",41,\"Scroll\",{\"follow\":\"end\",\"height\":100}],[\"insert\",2,41,0]]"));
    const MkwVkUiSnapshot *sf = frame();
    CHECK((by_id(sf, "a", 40)->flags & MKWVK_UI_FLAG_FOLLOW_END) && (by_id(sf, "a", 41)->flags & MKWVK_UI_FLAG_FOLLOW_END));
    CHECK(commit(a, "[[\"set\",40,{\"follow\":\"none\"}],[\"set\",41,{\"follow\":null}]]"));
    sf = frame();
    CHECK(!(by_id(sf, "a", 40)->flags & MKWVK_UI_FLAG_FOLLOW_END) && !(by_id(sf, "a", 41)->flags & MKWVK_UI_FLAG_FOLLOW_END));
    CHECK(commit(a, "[[\"remove\",40],[\"remove\",41]]"));
    frame();

    /* ---- refusals: a fault each, nothing changed ---- */
    CHECK(refused(a, "[[\"create\",10,\"Marquee\",{}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"onPress\":true}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"color\":\"red\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"fontFamily\":\"serif\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"textAlign\":\"stretch\"}]]"));   /* (start, center or end) */
    CHECK(refused(a, "[[\"create\",10,\"Row\",{\"textAlign\":\"end\"}]]"));      /* (a Text's only) */
    CHECK(refused(a, "[[\"create\",10,\"List\",{\"follow\":\"start\"}]]"));      /* (none or end) */
    CHECK(refused(a, "[[\"create\",10,\"Column\",{\"follow\":\"end\"}]]"));      /* (a Scroll's or a List's only) */
    CHECK(refused(a, "[[\"create\",10,\"Button\",{\"onPress\":\"yes\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Row\",{\"gap\":-1}]]"));
    CHECK(refused(a, "[[\"create\",10,\"World\",{\"at\":\"here\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"World\",{\"at\":{\"x\":1,\"y\":2}}]]"));   /* (a point is x, y and z) */
    CHECK(refused(a, "[[\"create\",10,\"World\",{\"at\":{\"actor\":{\"id\":0,\"generation\":1}}}]]"));
    CHECK(refused(a, "[[\"create\",10,\"World\",{\"offset\":{\"x\":0,\"y\":500,\"z\":0}}]]"));
    CHECK(refused(a, "[[\"create\",10,\"World\",{\"maxDistance\":5000}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"at\":{\"x\":0,\"y\":0,\"z\":0}}]]"));   /* (World's only) */
    CHECK(refused(a, "[[\"create\",0,\"Text\",null]]"));
    CHECK(refused(a, "[[\"create\",1,\"Text\",null]]"));   /* (exists) */
    CHECK(refused(a, "[[\"jump\",1]]"));
    CHECK(refused(a, "{\"ops\":[]}"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",null"));
    CHECK(refused(a, "[[\"mount\",1,\"world\",{}]]"));   /* (a Window on the World surface) */
    CHECK(refused(a, "[[\"create\",10,\"World\",{}],[\"mount\",10,\"world\",{}]]"));   /* (no at: no place) */
    CHECK(refused(a, "[[\"create\",10,\"World\",{}],[\"create\",11,\"World\",{}],[\"insert\",10,11,0]]"));
    /* atomic: the first op was applied, the second refused: neither stays */
    CHECK(refused(a, "[[\"create\",10,\"Text\",{}],[\"insert\",3,10,0]]"));   /* (a Text holds no children) */
    CHECK(commit(a, "[[\"create\",10,\"Text\",{}]]"));                        /* (10 was never kept) */
    /* an id removed is used again only after the commit that removed it */
    CHECK(refused(a, "[[\"remove\",10],[\"create\",10,\"Text\",{}]]"));
    CHECK(commit(a, "[[\"text\",10,\"still here\"]]"));
    CHECK(commit(a, "[[\"remove\",10]]"));
    CHECK(commit(a, "[[\"create\",10,\"Row\",{}]]"));
    CHECK(refused(a, "[[\"create\",11,\"Column\",{}],[\"insert\",10,11,0],[\"insert\",11,10,0]]"));   /* (inside itself) */
    CHECK(refused(a, "[[\"create\",12,\"Tab\",{}],[\"insert\",2,12,0]]"));
    CHECK(refused(a, "[[\"create\",12,\"Tabs\",{}],[\"create\",13,\"Text\",null],[\"insert\",12,13,0]]"));
    CHECK(refused(a, "[[\"text\",2,\"a column has no text\"]]"));
    CHECK(refused(a, "[[\"insert\",2,1,0]]"));   /* (1 is mounted) */
    CHECK(refused(a, "[[\"mount\",3,\"hud\",null]]"));   /* (3 is in a tree) */
    CHECK(refused(a, "[[\"create\",14,\"Window\",{}],[\"mount\",14,\"hud\",null]]"));   /* (a Window on the HUD) */
    {   /* text: 4096 bytes, not 4097 */
        char *big = (char *)malloc(4200);
        memset(big, 'x', 4097);
        big[4097] = 0;
        char *op = (char *)malloc(4300);
        snprintf(op, 4300, "[[\"text\",3,\"%s\"]]", big);
        CHECK(refused(a, op));
        big[4096] = 0;
        snprintf(op, 4300, "[[\"text\",3,\"%s\"]]", big);
        CHECK(commit(a, op));
        free(big), free(op);
    }
    {   /* props: 64 options of 128 bytes are more than 8 KiB with the rest */
        char *op = (char *)malloc(16384);
        size_t o = (size_t)snprintf(op, 16384, "[[\"create\",15,\"Choice\",{\"options\":[");
        for (int i = 0; i < 64; i++) o += (size_t)snprintf(op + o, 16384 - o, "%s\"%0128d\"", i ? "," : "", i);
        snprintf(op + o, 16384 - o, "]}]]");
        CHECK(refused(a, op));
        free(op);
    }
    {   /* depth: 64 deep (the root and 63 more), not 65 */
        char *op = (char *)malloc(1 << 16);
        size_t o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < 65; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Column\",null]", i ? "," : "", 100 + i);
        for (int i = 1; i < 65; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, ",[\"insert\",%d,%d,0]", 99 + i, 100 + i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(refused(a, op));
        o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < 64; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Column\",null]", i ? "," : "", 100 + i);
        for (int i = 1; i < 64; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, ",[\"insert\",%d,%d,0]", 99 + i, 100 + i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(commit(a, op));
        free(op);
        CHECK(commit(a, "[[\"remove\",100]]"));   /* (the whole chain with it) */
        CHECK(commit(a, "[[\"create\",163,\"Text\",null],[\"remove\",163]]"));   /* (its ids free again) */
    }
    {   /* nodes: a mod's MODUI_NODES, not one more (live now: 1, 2, 3, 10) */
        char *op = repeat("[\"create\",%d,\"Text\",null]", 1000, MODUI_NODES - 4);
        CHECK(commit(a, op));
        free(op);
        CHECK(refused(a, "[[\"create\",9999,\"Text\",null]]"));
        op = repeat("[\"remove\",%d]", 1000, MODUI_NODES - 4);
        CHECK(commit(a, op));
        free(op);
        CHECK(commit(a, "[[\"create\",9999,\"Text\",null]]"));
    }
    {   /* ops: MODUI_OPS in a batch, not one more */
        char *op = repeat("[\"text\",3,\"%d\"]", 0, MODUI_OPS + 1);
        CHECK(refused(a, op));
        free(op);
        op = repeat("[\"text\",3,\"%d\"]", 0, MODUI_OPS);
        CHECK(commit(a, op));
        free(op);
    }
    {   /* a full tree in one batch, as a resync sends it: a Hud and MODUI_NODES - 1 Texts, each made, given its text and
           inserted, then the mount (3 ops a node and one: within MODUI_OPS) */
        ModRt *e = mod("e");
        const int n = MODUI_NODES - 1;
        size_t cap = (size_t)n * 96 + 256, o = 0;
        char *op = (char *)malloc(cap);
        o += (size_t)snprintf(op + o, cap - o, "[[\"create\",1,\"Hud\",{}]");
        for (int i = 0; i < n; i++)
            o += (size_t)snprintf(op + o, cap - o, ",[\"create\",%d,\"Text\",null],[\"text\",%d,\"t%d\"],[\"insert\",1,%d,0]",
                                  2 + i, 2 + i, i, 2 + i);   /* (0: last, in order) */
        o += (size_t)snprintf(op + o, cap - o, ",[\"mount\",1,\"hud\",{}]]");
        CHECK(o < cap && 3 * n + 2 <= MODUI_OPS);
        CHECK(commit(e, op));
        free(op);
        CHECK(refused(e, "[[\"create\",99999,\"Text\",null]]"));   /* (full) */
        CHECK(commit(e, "[[\"reset\"]]"));
    }
    /* windows: 4 (main and three more), a fifth refused, an id twice refused */
    CHECK(commit(a, "[[\"create\",21,\"Window\",{}],[\"create\",22,\"Window\",{}],[\"create\",23,\"Window\",{\"id\":\"w3\"}],"
                    "[\"mount\",21,\"window\",{\"id\":\"w1\"}],[\"mount\",22,\"window\",{\"id\":\"w2\",\"focus\":false}],"
                    "[\"mount\",23,\"window\"]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",{\"id\":\"w4\"}]]"));
    CHECK(commit(a, "[[\"unmount\",23]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",{\"id\":\"w1\"}]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",null]]"));   /* (no id) */
    /* HUD roots: 8, not 9 */
    {
        char *op = repeat("[\"create\",%d,\"Hud\",null]", 30, 9);
        CHECK(commit(a, op));
        free(op);
        op = repeat("[\"mount\",%d,\"hud\",null]", 30, 8);
        CHECK(commit(a, op));
        free(op);
        CHECK(refused(a, "[[\"mount\",38,\"hud\",null]]"));
        op = repeat("[\"unmount\",%d]", 30, 8);
        CHECK(commit(a, op));
        free(op);
    }
    /* the settings page: one */
    CHECK(commit(a, "[[\"create\",40,\"SettingsPage\",null],[\"mount\",40,\"settings\"]]"));
    CHECK(refused(a, "[[\"create\",41,\"Column\",null],[\"mount\",41,\"settings\"]]"));
    CHECK(commit(a, "[[\"remove\",40]]"));   /* (a mounted root removed: unmounted with it) */
    CHECK(commit(a, "[[\"create\",41,\"Column\",null],[\"mount\",41,\"settings\"]]"));

    /* ---- set merges; null takes a prop off ---- */
    CHECK(commit(a, "[[\"create\",20,\"Slider\",{\"label\":\"Volume\",\"min\":0,\"max\":10,\"value\":3,\"onChange\":true}],"
                    "[\"insert\",2,20,0],[\"set\",20,{\"value\":5,\"label\":null}]]"));
    CHECK(refused(a, "[[\"set\",20,{\"options\":[]}]]"));   /* (a Slider's: no options) */
    const MkwVkUiSnapshot *s3 = frame();
    const MkwVkUiNode *sl = by_id(s3, "a", 20);
    CHECK(sl && sl->value == 5 && sl->min == 0 && sl->max == 10 && !sl->label && (sl->events & MKWVK_UI_WANT_CHANGE));
    CHECK(surfaces(s3, MKWVK_UI_SURFACE_WINDOW) == 3 && surfaces(s3, MKWVK_UI_SURFACE_SETTINGS) == 1);

    /* ---- slots: other mods' roots, in load order ---- */
    CHECK(commit(a, "[[\"slot\",2,\"panel\"]]"));
    CHECK(refused(a, "[[\"slot\",10,\"panel\"]]"));   /* (the name is taken) */
    CHECK(refused(a, "[[\"slot\",3,\"x\"]]"));        /* (a Text holds nothing) */
    CHECK(commit(b, "[[\"create\",1,\"Text\",null],[\"text\",1,\"from b\"],[\"mount\",1,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
    CHECK(commit(c, "[[\"create\",1,\"Text\",null],[\"text\",1,\"from c\"],[\"mount\",1,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}],"
                    "[\"create\",2,\"Text\",null],[\"mount\",2,\"slot\",{\"mod\":\"nobody\",\"name\":\"panel\"}]]"));
    CHECK(refused(c, "[[\"create\",3,\"Text\",null],[\"mount\",3,\"slot\",{\"mod\":\"a\"}]]"));
    const MkwVkUiSnapshot *s4 = frame();
    {
        const MkwVkUiNode *panel = by_id(s4, "a", 2);
        CHECK(panel && (panel->flags & MKWVK_UI_FLAG_SLOT));
        int kids[8], n = 0;
        for (int k = panel->first; k >= 0 && n < 8; k = s4->nodes[k].next) kids[n++] = k;
        CHECK(n == 4 && s4->nodes[kids[0]].id == 3 && s4->nodes[kids[1]].id == 20);   /* (its own first, as inserted) */
        CHECK(!strcmp(s4->mods[s4->nodes[kids[2]].mod].id, "b") && !strcmp(s4->nodes[kids[2]].text, "from b"));
        CHECK(!strcmp(s4->mods[s4->nodes[kids[3]].mod].id, "c") && !strcmp(s4->nodes[kids[3]].text, "from c"));
        CHECK(s4->nodes[kids[3]].parent == index_of(s4, panel));
        CHECK(!by_id(s4, "c", 2));   /* (a slot nobody declares: not shown) */
    }
    ModRt *run2[3] = {a, c, b};   /* (another load order: c's root before b's) */
    modrt_running = run2;
    CHECK(commit(a, "[[\"text\",3,\"again\"]]"));
    const MkwVkUiSnapshot *s5 = frame();
    {
        const MkwVkUiNode *panel = by_id(s5, "a", 2);
        int k = panel->first;
        k = s5->nodes[k].next, k = s5->nodes[k].next;
        CHECK(!strcmp(s5->mods[s5->nodes[k].mod].id, "c") && !strcmp(s5->mods[s5->nodes[s5->nodes[k].next].mod].id, "b"));
    }
    modrt_running = run;

    /* ---- the HUD: roots in load order with their region, anchor and margin ---- */
    CHECK(commit(b, "[[\"create\",5,\"Hud\",{\"region\":\"top-right\"}],[\"mount\",5,\"hud\",null]]"));
    CHECK(commit(c, "[[\"create\",5,\"Column\",null],[\"mount\",5,\"hud\",{\"region\":\"top-right\",\"anchor\":\"start\",\"margin\":10}]]"));
    CHECK(refused(c, "[[\"create\",6,\"Column\",null],[\"mount\",6,\"hud\",{\"corner\":\"top\"}]]"));
    const MkwVkUiSnapshot *s6 = frame();
    const int windows6 = surfaces(s6, MKWVK_UI_SURFACE_WINDOW);   /* (s6 is given back two snapshots later) */
    {
        int k = 0;
        const MkwVkUiSurface *h[2];
        for (uint32_t i = 0; i < s6->nsurfaces; i++)
            if (s6->surfaces[i].kind == MKWVK_UI_SURFACE_HUD && k < 2) h[k++] = &s6->surfaces[i];
        CHECK(k == 2 && !strcmp(s6->mods[h[0]->mod].id, "b") && !strcmp(s6->mods[h[1]->mod].id, "c"));
        CHECK(h[0]->region == MKWVK_UI_REGION_TOP_RIGHT && h[0]->anchor == MKWVK_UI_ALIGN_DEFAULT && h[0]->margin == 32);
        CHECK(h[1]->region == MKWVK_UI_REGION_TOP_RIGHT && h[1]->anchor == MKWVK_UI_ALIGN_START && h[1]->margin == 10);
        CHECK(s6->surfaces[0].kind == MKWVK_UI_SURFACE_HUD);   /* (the HUD first, then the windows, then the settings) */
    }

    /* ---- events: to the owning mod's sink, in order; a closed window hidden at once, and nothing from it after its close
       (a submit in it after the close dropped, a second close one notice) ---- */
    modrt_ui_set_event_sink(a, sink, NULL);
    const uint32_t sa = serial_of(s6, "a"), sb = serial_of(s6, "b");
    CHECK(sa && sb && sa != sb);
    MkwVkUiEvent e;
    memset(&e, 0, sizeof e);
    e.mod = sa, e.node = 20, e.kind = MKWVK_UI_EVENT_CHANGE, e.value_kind = MKWVK_UI_VALUE_NUMBER, e.a = 7;
    modui_host_post(&e);
    e.node = 1, e.kind = MKWVK_UI_EVENT_CLOSE, e.value_kind = MKWVK_UI_VALUE_NONE;
    modui_host_post(&e);
    e.mod = sb, e.node = 5, e.kind = MKWVK_UI_EVENT_PRESS;   /* (b has no sink: dropped) */
    modui_host_post(&e);
    e.mod = sa, e.node = 3, e.kind = MKWVK_UI_EVENT_SUBMIT, e.value_kind = MKWVK_UI_VALUE_TEXT, e.text = "typed", e.text_len = 5;
    modui_host_post(&e);   /* (in the window "main", after its close: dropped) */
    e.node = 1, e.kind = MKWVK_UI_EVENT_CLOSE, e.value_kind = MKWVK_UI_VALUE_NONE, e.text = NULL, e.text_len = 0;
    modui_host_post(&e);   /* (closed again: one notice) */
    e.node = 99, e.kind = MKWVK_UI_EVENT_SUBMIT, e.value_kind = MKWVK_UI_VALUE_TEXT, e.text = "typed", e.text_len = 5;
    modui_host_post(&e);   /* (a node in no window: as it came) */
    modui_frame_begin();
    CHECK(sink_calls == 1 && ngot == 3);
    CHECK(got[0].node == 20 && got[0].kind == MKWVK_UI_EVENT_CHANGE && got[0].a == 7);
    CHECK(got[1].node == 1 && got[1].kind == MKWVK_UI_EVENT_CLOSE);
    CHECK(got[2].node == 99 && got[2].kind == MKWVK_UI_EVENT_SUBMIT && !strcmp(got_text[2], "typed") &&
          !strcmp(modui_event_name(got[2].kind), "submit"));
    const MkwVkUiSnapshot *s7 = frame();
    CHECK(windows6 == 3 && surfaces(s7, MKWVK_UI_SURFACE_WINDOW) == windows6 - 1);
    for (uint32_t i = 0; i < s7->nsurfaces; i++) CHECK(!(s7->surfaces[i].key && !strcmp(s7->surfaces[i].key, "main")));
    CHECK(commit(a, "[[\"mount\",1,\"window\",{\"id\":\"main\"}]]"));   /* (mounted again: open again) */
    const MkwVkUiSnapshot *s8 = frame();
    CHECK(surfaces(s8, MKWVK_UI_SURFACE_WINDOW) == windows6);
    /* past the queue's size: dropped */
    ngot = 0;
    e.kind = MKWVK_UI_EVENT_PRESS, e.value_kind = MKWVK_UI_VALUE_NONE;
    for (int i = 0; i < MODUI_EVENTS + 40; i++) modui_host_post(&e);
    modui_frame_begin();
    CHECK(ngot == MODUI_EVENTS);
    ngot = 0;
    modui_frame_begin();
    CHECK(ngot == 0);

    /* ---- a mod gone: its roots out of the other mods' slots and the HUD ---- */
    modui_mod_gone(b);
    ModRt *run3[2] = {a, c};
    modrt_running = run3, modrt_nrunning = 2;
    e.mod = sb, e.node = 5, e.kind = MKWVK_UI_EVENT_PRESS;   /* (for a mod that is gone: dropped) */
    modui_host_post(&e);
    modui_frame_begin();
    const MkwVkUiSnapshot *s9 = frame();
    CHECK(s9 && !by_id(s9, "b", 1) && by_id(s9, "c", 1) && surfaces(s9, MKWVK_UI_SURFACE_HUD) == 1 && s9->nmods == 2);
    /* (a and c share a name: each is told apart by its id) */
    CHECK(!strcmp(s9->mods[0].name, "Alpha (a)") && !strcmp(s9->mods[1].name, "Alpha (c)"));

    /* ---- a stopped mod: refused, no fault ---- */
    a->stopped = 1;
    const int before = faults;
    CHECK(!commit(a, "[[\"text\",3,\"x\"]]") && faults == before);
    a->stopped = 0;

    /* ---- the slots' cap: a removed slot leaves the count in its batch, and comes back when the batch is refused ---- */
    {
        ModRt *f = mod("f");
        char *op = (char *)malloc(1 << 16);
        size_t o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < MODUI_SLOTS; i++)
            o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Row\",{}],[\"slot\",%d,\"s%d\"]", i ? "," : "",
                                  1 + i, 1 + i, i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(commit(f, op));
        free(op);
        CHECK(refused(f, "[[\"create\",900,\"Row\",{}],[\"slot\",900,\"more\"]]"));   /* (the cap) */
        /* removed and declared again in one batch: within the cap */
        CHECK(commit(f, "[[\"remove\",1],[\"create\",901,\"Row\",{}],[\"slot\",901,\"again\"]]"));
        /* a remove in a refused batch: the slot counts again after it */
        CHECK(refused(f, "[[\"remove\",2],[\"text\",2,\"x\"]]"));
        CHECK(refused(f, "[[\"create\",902,\"Row\",{}],[\"slot\",902,\"more\"]]"));
        CHECK(commit(f, "[[\"reset\"]]"));
        CHECK(commit(f, "[[\"create\",903,\"Row\",{}],[\"slot\",903,\"s0\"]]"));   /* (none counted after a reset) */
        /* a Window's id is a name, as mount's opts.id is */
        CHECK(refused(f, "[[\"create\",904,\"Window\",{\"id\":\"two words\"}]]"));
        CHECK(commit(f, "[[\"create\",904,\"Window\",{\"id\":\"w.1\"}],[\"mount\",904,\"window\"]]"));
    }

    /* ---- a refused batch puts back what it did to nodes that were there: their text, their place, their mount ---- */
    {
        ModRt *g = mod("g");
        ModRt *run4[4] = {a, b, c, g};
        modrt_running = run4, modrt_nrunning = 4;
        CHECK(commit(g, "[[\"create\",1,\"Hud\",{}],[\"create\",2,\"Column\",{}],[\"create\",3,\"Text\",null],"
                        "[\"text\",3,\"kept\"],[\"insert\",1,2,0],[\"insert\",2,3,0],[\"create\",4,\"Row\",{}],"
                        "[\"insert\",1,4,0],[\"mount\",1,\"hud\",{}],[\"create\",5,\"Window\",{\"id\":\"gw\"}]]"));
        const MkwVkUiSnapshot *before = frame();
        CHECK(before && by_id(before, "g", 3) && !strcmp(by_id(before, "g", 3)->text, "kept"));
        /* text changed, the Text moved under the Row, the Hud unmounted and the Window mounted, then a refusal */
        CHECK(refused(g, "[[\"text\",3,\"changed\"],[\"insert\",4,3,0],[\"unmount\",1],[\"mount\",5,\"window\"],"
                         "[\"text\",99,\"x\"]]"));
        CHECK(commit(g, "[[\"create\",6,\"Text\",null]]"));   /* (something to publish: the rest as it was) */
        const MkwVkUiSnapshot *after = frame();
        const MkwVkUiNode *t = after ? by_id(after, "g", 3) : NULL;
        CHECK(t && !strcmp(t->text, "kept") && t->parent == index_of(after, by_id(after, "g", 2)));
        int g_hud = 0, g_window = 0;
        for (uint32_t i = 0; i < after->nsurfaces; i++) {
            const char *owner = after->mods[after->surfaces[i].mod].id;
            if (!strcmp(owner, "g")) g_hud += after->surfaces[i].kind == MKWVK_UI_SURFACE_HUD,
                                     g_window += after->surfaces[i].kind == MKWVK_UI_SURFACE_WINDOW;
        }
        CHECK(g_hud == 1 && g_window == 0);
        /* the slot fills' cap: MODUI_SLOT_FILLS roots in slots, not one more */
        {
            char *op = (char *)malloc(1 << 16);
            size_t o = (size_t)snprintf(op, 1 << 16, "[");
            for (int i = 0; i < MODUI_SLOT_FILLS; i++)
                o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Text\",null],[\"mount\",%d,\"slot\","
                                      "{\"mod\":\"a\",\"name\":\"panel\"}]", i ? "," : "", 100 + i, 100 + i);
            snprintf(op + o, (1 << 16) - o, "]");
            CHECK(commit(g, op));
            free(op);
            CHECK(refused(g, "[[\"create\",200,\"Text\",null],[\"mount\",200,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        }
        /* a stopped mod: refused with no fault, even a batch that would be applied */
        g->stopped = 1;
        const int f0 = faults;
        CHECK(!commit(g, "[[\"create\",300,\"Text\",null]]") && faults == f0);
        g->stopped = 0;
        CHECK(commit(g, "[[\"reset\"]]"));
        frame();
        modrt_running = run, modrt_nrunning = 3;
    }

    /* ---- reset: every node of the mod's gone in one op (the reconciler's resync), journaled like the others ---- */
    {
        ModRt *d = mod("d");
        CHECK(commit(d, "[[\"create\",1,\"Hud\",{}],[\"create\",2,\"Text\",null],[\"insert\",1,2,0],"
                        "[\"create\",3,\"Row\",{}],[\"mount\",1,\"hud\",{}]]"));
        CHECK(refused(d, "[[\"reset\"],[\"text\",2,\"x\"]]"));     /* (removed by this batch) */
        CHECK(commit(d, "[[\"text\",2,\"still\"]]"));                 /* (the refused reset changed nothing) */
        CHECK(refused(d, "[[\"reset\",1]]"));
        CHECK(commit(d, "[[\"reset\"]]"));
        CHECK(refused(d, "[[\"text\",2,\"x\"]]") && refused(d, "[[\"remove\",3]]"));
        CHECK(commit(d, "[[\"create\",1,\"Hud\",{}],[\"mount\",1,\"hud\",{}]]"));   /* (its ids free again) */
        CHECK(commit(d, "[[\"reset\"],[\"create\",9,\"Hud\",{}],[\"mount\",9,\"hud\",{}]]"));
    }

    /* ---- the surfaces' permissions (spec 11.6): each surface its own, a slot any of the three; refused whole ---- */
    {
        ModRt *p = mod("p");
        p->granted = 1u << LSAPI_PERM_UI_HUD;
        CHECK(commit(p, "[[\"create\",1,\"Hud\",{}],[\"mount\",1,\"hud\",{}]]"));
        CHECK(refused(p, "[[\"create\",2,\"Window\",{\"id\":\"w\"}],[\"mount\",2,\"window\",{}]]"));
        CHECK(refused(p, "[[\"create\",3,\"SettingsPage\",{}],[\"mount\",3,\"settings\",{}]]"));
        CHECK(commit(p, "[[\"create\",4,\"Text\",null],[\"mount\",4,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        p->granted = 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(commit(p, "[[\"create\",5,\"SettingsPage\",{}],[\"mount\",5,\"settings\",{}]]"));
        CHECK(refused(p, "[[\"create\",6,\"Hud\",{}],[\"mount\",6,\"hud\",{}]]"));
        p->granted = 0;
        CHECK(refused(p, "[[\"create\",7,\"Text\",null],[\"mount\",7,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        CHECK(commit(p, "[[\"create\",8,\"Text\",null]]"));   /* (a tree not mounted needs nothing) */
        p->granted = 1u << LSAPI_PERM_UI_HUD | 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(commit(p, "[[\"reset\"]]"));
        frame();
    }

    /* ---- World roots: placed by the host each frame, hidden when they cannot be shown, at most 64, ui.hud's ---- */
    {
        ModRt *g = mod("g");
        ModRt *only[1] = {g};
        modrt_running = only, modrt_nrunning = 1;
        actor_live[3] = 1, actor_at[3][0] = 2, actor_at[3][1] = 0, actor_at[3][2] = -10;
        CHECK(commit(g, "[[\"create\",1,\"World\",{\"at\":{\"x\":0,\"y\":1,\"z\":-10}}],[\"create\",2,\"Text\",null],"
                        "[\"text\",2,\"Octorok\"],[\"insert\",1,2,0],[\"mount\",1,\"world\",{}],"
                        "[\"create\",3,\"World\",{\"at\":{\"actor\":{\"id\":3,\"generation\":1}},\"offset\":{\"x\":0,\"y\":2,\"z\":0},"
                        "\"maxDistance\":40,\"fade\":0}],[\"mount\",3,\"world\",{}],"
                        "[\"create\",4,\"Text\",null],[\"mount\",4,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":5}}],"
                        "[\"create\",5,\"Text\",null],[\"mount\",5,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":-35}}],"
                        "[\"create\",6,\"Hud\",{}],[\"mount\",6,\"hud\",{}]]"));
        const MkwVkUiSnapshot *s = frame();
        CHECK(s && world_of(s, 3) && !world_of(s, 4) && s->surfaces[0].kind == MKWVK_UI_SURFACE_WORLD &&
              s->surfaces[4].kind == MKWVK_UI_SURFACE_HUD);   /* (World roots first, in the order mounted) */
        const MkwVkUiSurface *p0 = world_of(s, 0), *p1 = world_of(s, 1), *p2 = world_of(s, 2), *p3 = world_of(s, 3);
        CHECK(p0->visible && fabsf(p0->fx - 0.5f) < 1e-6f && fabsf(p0->fy - 0.45f) < 1e-6f && fabsf(p0->depth - 10) < 1e-4f);
        CHECK(s->nodes[p0->root].type == MKWVK_UI_WORLD && !strcmp(s->nodes[s->nodes[p0->root].first].text, "Octorok"));
        CHECK(p0->alpha > 0.99f);   /* (10 m of 30: no fade yet) */
        CHECK(p1->visible && fabsf(p1->fx - 0.6f) < 1e-6f && fabsf(p1->fy - 0.4f) < 1e-6f && p1->alpha == 1.0f);   /* (the actor, offset) */
        CHECK(!p2->visible);   /* (behind the camera) */
        CHECK(!p3->visible);   /* (35 m: past the default 30) */
        /* the line once a second while any World root exists: how many, how many shown, why the others are not */
        CHECK(world_lines == 1 && !strcmp(world_said, "mods: world: 4 roots, 2 visible; hidden: 1 behind, 0 off screen, 1 far, "
                                                      "0 gone, 0 no view, 0 occluded (the view: the test's)"));
        const uint64_t layout = s->layout;
        CHECK(frame() == s);   /* (nothing moved: no new snapshot) */
        CHECK(world_lines == 1);   /* (not again within the second) */
        actor_at[3][0] = -2;   /* the actor moves: a new snapshot, the same trees */
        const MkwVkUiSnapshot *t2 = frame();
        CHECK(t2 != s && t2->layout == layout && t2->nnodes == s->nnodes && fabsf(world_of(t2, 1)->fx - 0.4f) < 1e-6f);
        actor_live[3] = 0;   /* gone: hidden, its root kept */
        now_ns = 1000000000LL;   /* (a second on: said again) */
        const MkwVkUiSnapshot *t3 = frame();
        CHECK(t3 != t2 && !world_of(t3, 1)->visible && t3->layout == layout);
        CHECK(world_lines == 2 && !strcmp(world_said, "mods: world: 4 roots, 1 visible; hidden: 1 behind, 0 off screen, 1 far, "
                                                      "1 gone, 0 no view, 0 occluded (the view: the test's)"));
        view_on = 0;   /* no gameplay view: all hidden */
        now_ns = 2000000000LL;
        const MkwVkUiSnapshot *t4 = frame();
        CHECK(!world_of(t4, 0)->visible && t4->layout == layout);
        CHECK(world_lines == 3 && !strcmp(world_said, "mods: world: 4 roots, 0 visible; hidden: 0 behind, 0 off screen, 0 far, "
                                                      "1 gone, 3 no view, 0 occluded (the view: none in the test)"));
        view_on = 1;
        /* a fade: 27 m of 30 with the default fade (a fifth, 6 m) is half shown */
        CHECK(commit(g, "[[\"set\",1,{\"at\":{\"x\":0,\"y\":0,\"z\":-27}}]]"));
        const MkwVkUiSnapshot *t5 = frame();
        CHECK(t5->layout != layout && fabsf(world_of(t5, 0)->alpha - 0.5f) < 1e-4f);
        /* its point (at plus offset, metres: where an occlude "depth" root stands in the scene), 0 while hidden; its metres */
        CHECK(world_of(t5, 0)->point[0] == 0 && world_of(t5, 0)->point[1] == 0 && world_of(t5, 0)->point[2] == -27.0f);
        CHECK(!world_of(t5, 2)->visible && world_of(t5, 2)->point[0] == 0 && world_of(t5, 2)->point[2] == 0);
        CHECK(world_of(t5, 0)->metres == 0);
        /* occlude: "hide" when not given; a World's prop ("hide", "fade", "none", or true and false as the spec writes it) or
           its mount's opts, over the prop; anything else refused */
        CHECK(world_of(t5, 0)->occlude == MKWVK_UI_OCCLUDE_HIDE && world_of(t5, 2)->occlude == MKWVK_UI_OCCLUDE_HIDE);
        CHECK(commit(g, "[[\"set\",3,{\"occlude\":\"fade\"}]]"));
        CHECK(world_of(frame(), 1)->occlude == MKWVK_UI_OCCLUDE_FADE);
        CHECK(commit(g, "[[\"set\",3,{\"occlude\":false}]]"));
        CHECK(world_of(frame(), 1)->occlude == MKWVK_UI_OCCLUDE_NONE);
        CHECK(commit(g, "[[\"set\",3,{\"occlude\":true}]]"));
        CHECK(world_of(frame(), 1)->occlude == MKWVK_UI_OCCLUDE_HIDE);
        /* "depth": drawn in the scene, each pixel tested (the renderer's world layer); a prop or a mount's opts */
        CHECK(commit(g, "[[\"set\",3,{\"occlude\":\"depth\",\"metres\":0.6}]]"));
        CHECK(world_of(frame(), 1)->occlude == MKWVK_UI_OCCLUDE_DEPTH && fabsf(world_of(frame(), 1)->metres - 0.6f) < 1e-6f);
        CHECK(commit(g, "[[\"set\",3,{\"occlude\":\"hide\",\"metres\":null}]]"));
        CHECK(world_of(frame(), 1)->occlude == MKWVK_UI_OCCLUDE_HIDE && world_of(frame(), 1)->metres == 0);
        CHECK(refused(g, "[[\"set\",3,{\"occlude\":\"Depth\"}]]"));
        CHECK(refused(g, "[[\"set\",3,{\"occlude\":\"sometimes\"}]]"));
        CHECK(refused(g, "[[\"create\",8,\"Text\",{\"occlude\":\"none\"}]]"));   /* (a World's alone) */
        CHECK(commit(g, "[[\"unmount\",4],[\"mount\",4,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":5},\"occlude\":\"none\"}]]"));
        CHECK(world_of(frame(), 3)->occlude == MKWVK_UI_OCCLUDE_NONE);   /* (mounted again: the last of the four) */
        CHECK(commit(g, "[[\"unmount\",4],[\"mount\",4,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":5},\"occlude\":\"depth\"}]]"));
        CHECK(world_of(frame(), 3)->occlude == MKWVK_UI_OCCLUDE_DEPTH);
        CHECK(commit(g, "[[\"unmount\",4],[\"mount\",4,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":5},\"occlude\":\"none\"}]]"));
        CHECK(refused(g, "[[\"unmount\",4],[\"mount\",4,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":5},\"occlude\":3}]]"));
        /* the renderer's OCCLUDED event (a root's point behind the scene's depth): the host's own, counted in the line as
           placed but occluded, never the mod's; out again, it is visible again */
        modrt_ui_set_event_sink(g, sink, NULL);
        ngot = 0;
        const uint32_t sg = serial_of(frame(), "g");   /* (the newest snapshot: t5 is freed by now) */
        memset(&e, 0, sizeof e);
        e.mod = sg, e.node = 1, e.kind = MKWVK_UI_EVENT_OCCLUDED, e.value_kind = MKWVK_UI_VALUE_BOOL, e.a = 1;
        modui_host_post(&e);
        now_ns = 3000000000LL;
        modui_frame_begin();
        frame();
        CHECK(ngot == 0 && !strcmp(modui_event_name(MKWVK_UI_EVENT_OCCLUDED), "occluded"));
        CHECK(world_lines == 4 && !strcmp(world_said, "mods: world: 4 roots, 0 visible; hidden: 1 behind, 0 off screen, 1 far, "
                                                      "1 gone, 0 no view, 1 occluded (the view: the test's)"));
        e.a = 0;
        modui_host_post(&e);
        now_ns = 4000000000LL;
        modui_frame_begin();
        frame();
        CHECK(ngot == 0 && world_lines == 5 &&
              !strcmp(world_said, "mods: world: 4 roots, 1 visible; hidden: 1 behind, 0 off screen, 1 far, 1 gone, 0 no view, "
                                  "0 occluded (the view: the test's)"));
        modrt_ui_set_event_sink(g, NULL, NULL);
        /* a World is display only: no child that is a surface; a World root has no focus (it is no window) */
        CHECK(refused(g, "[[\"create\",7,\"Window\",{\"id\":\"x\"}],[\"insert\",1,7,0]]"));
        CHECK(!modui_window_open(g));
        /* at most 64 */
        char *many = repeat("[\"create\",%d,\"Text\",null]", 100, 60);
        CHECK(commit(g, many));
        free(many);
        char ops[8192];
        size_t o = 0;
        o += (size_t)snprintf(ops + o, sizeof ops - o, "[");
        for (int i = 0; i < 60; i++)
            o += (size_t)snprintf(ops + o, sizeof ops - o, "%s[\"mount\",%d,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":-5}}]",
                                  i ? "," : "", 100 + i);
        snprintf(ops + o, sizeof ops - o, "]");
        CHECK(commit(g, ops));   /* (60 and the 4 before: 64) */
        CHECK(refused(g, "[[\"create\",200,\"Text\",null],[\"mount\",200,\"world\",{\"at\":{\"x\":0,\"y\":0,\"z\":-5}}]]"));
        /* ui.hud's: without it refused, and one taken back is not drawn */
        g->granted = 1u << LSAPI_PERM_UI_WINDOW;
        CHECK(refused(g, "[[\"create\",201,\"World\",{\"at\":{\"x\":0,\"y\":0,\"z\":-5}}],[\"mount\",201,\"world\",{}]]"));
        modui_permissions_changed();
        const MkwVkUiSnapshot *t6 = frame();
        CHECK(t6 && !world_of(t6, 0));
        CHECK(commit(g, "[[\"reset\"]]"));
        frame();
    }

    /* ---- the HUD with the game's: a root hides while the game hides its own HUD (hideWithGame, the default), one mounted
       with hideWithGame false stays; the game is asked only while such a root exists (gate 5) ---- */
    {
        ModRt *h = mod("h");
        ModRt *only[1] = {h};
        modrt_running = only, modrt_nrunning = 1;
        CHECK(commit(h, "[[\"create\",1,\"Hud\",{}],[\"mount\",1,\"hud\",{\"hideWithGame\":false}]]"));
        game_hud_asked = 0, game_hud_on = 0;
        const MkwVkUiSnapshot *s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_HUD) == 1 && game_hud_asked == 0);   /* (none follows it: nothing asked) */
        CHECK(commit(h, "[[\"create\",2,\"Hud\",{}],[\"mount\",2,\"hud\",{}],"
                        "[\"create\",3,\"Hud\",{}],[\"mount\",3,\"hud\",{\"hideWithGame\":true}]]"));
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_HUD) == 1 && game_hud_asked == 1);   /* (only the one kept alone) */
        CHECK(s->nodes[s->surfaces[0].root].id == 1);
        game_hud_on = 1;
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_HUD) == 3);   /* (the game shows its HUD again: all three, from this frame) */
        const uint64_t serial = s->serial;
        CHECK(frame()->serial == serial);                      /* (nothing changed: no new snapshot) */
        game_hud_on = 0;
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_HUD) == 1);
        CHECK(refused(h, "[[\"create\",4,\"Hud\",{}],[\"mount\",4,\"hud\",{\"hideWithGame\":1}]]"));
        CHECK(refused(h, "[[\"create\",5,\"Window\",{\"id\":\"w\"}],[\"mount\",5,\"window\",{\"hideWithGame\":false}]]"));
        CHECK(commit(h, "[[\"reset\"]]"));
        game_hud_on = 1;
        frame();
    }

    /* ---- a debug page (snapshot version 10): ui.settings's, one a mod, mounted closed and listed with no tree; opened by
       the player (OPEN on its node) it is a fullscreen window with the focus, titled by its DebugPage, the mod hears open;
       closed (CLOSE) it is listed again with no tree, the mod hears close; one notice each, input dropped while closed ---- */
    {
        ModRt *d = mod("d");
        ModRt *only[1] = {d};
        modrt_running = only, modrt_nrunning = 1;
        d->granted = 1u << LSAPI_PERM_UI_WINDOW;
        CHECK(refused(d, "[[\"create\",1,\"DebugPage\",{}],[\"mount\",1,\"debug\"]]"));   /* (ui.settings's) */
        d->granted = 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(refused(d, "[[\"create\",1,\"Window\",{\"id\":\"w\"}],[\"mount\",1,\"debug\"]]"));   /* (a Window is no page) */
        CHECK(refused(d, "[[\"create\",1,\"DebugPage\",{}],[\"mount\",1,\"debug\",{\"focus\":true}]]"));   /* (no opts) */
        CHECK(refused(d, "[[\"create\",1,\"DebugPage\",{\"fullscreen\":true}]]"));   /* (a Window's prop) */
        CHECK(refused(d, "[[\"create\",1,\"Column\",null],[\"create\",2,\"DebugPage\",null],[\"insert\",1,2,0]]"));
        CHECK(commit(d, "[[\"create\",1,\"DebugPage\",{\"title\":\"Enemies\",\"onOpen\":true,\"onClose\":true,"
                        "\"padding\":8}],[\"create\",2,\"Button\",{\"onPress\":true}],[\"insert\",1,2,0],"
                        "[\"create\",3,\"Text\",null],[\"text\",3,\"rows\"],[\"insert\",1,3,0],[\"mount\",1,\"debug\"]]"));
        CHECK(refused(d, "[[\"create\",4,\"DebugPage\",{}],[\"mount\",4,\"debug\"]]"));   /* (one a mod) */
        CHECK(!modui_window_open(d));
        const MkwVkUiSnapshot *s = frame();
        CHECK(s && s->version == MKWVK_UI_SNAPSHOT_VERSION && surfaces(s, MKWVK_UI_SURFACE_DEBUG) == 1);
        const MkwVkUiSurface *sf = &s->surfaces[s->nsurfaces - 1];
        CHECK(sf->kind == MKWVK_UI_SURFACE_DEBUG && sf->root == -1 && sf->node == 1 && !by_id(s, "d", 2));   /* (closed) */
        const uint32_t sd = serial_of(s, "d");
        modrt_ui_set_event_sink(d, sink, NULL);
        ngot = 0;
        MkwVkUiEvent e;
        memset(&e, 0, sizeof e);
        e.mod = sd, e.node = 2, e.kind = MKWVK_UI_EVENT_PRESS;   /* (a press in it while closed: dropped) */
        modui_host_post(&e);
        e.node = 1, e.kind = MKWVK_UI_EVENT_CLOSE;   /* (closed already: no notice) */
        modui_host_post(&e);
        e.kind = MKWVK_UI_EVENT_OPEN;   /* (the player opens it: one notice) */
        modui_host_post(&e);
        modui_host_post(&e);
        e.node = 2, e.kind = MKWVK_UI_EVENT_PRESS;   /* (after the open: kept) */
        modui_host_post(&e);
        modui_frame_begin();
        CHECK(ngot == 2 && got[0].node == 1 && got[0].kind == MKWVK_UI_EVENT_OPEN && !strcmp(modui_event_name(got[0].kind), "open"));
        CHECK(got[1].node == 2 && got[1].kind == MKWVK_UI_EVENT_PRESS && modui_window_open(d));
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_DEBUG) == 1);
        sf = &s->surfaces[s->nsurfaces - 1];
        CHECK(sf->kind == MKWVK_UI_SURFACE_DEBUG && sf->root >= 0 && s->nodes[sf->root].id == 1 && sf->node == 1);
        CHECK(sf->fullscreen && sf->focus && !strcmp(sf->key, MKWVK_UI_DEBUG_KEY) && !strcmp(sf->title, "Enemies"));
        CHECK(s->nodes[sf->root].type == MKWVK_UI_DEBUG_PAGE && (s->nodes[sf->root].events & MKWVK_UI_WANT_OPEN) &&
              (s->nodes[sf->root].events & MKWVK_UI_WANT_CLOSE) && by_id(s, "d", 2) && !strcmp(by_id(s, "d", 3)->text, "rows"));
        const uint64_t opened = sf->opened;
        ngot = 0;
        e.node = 1, e.kind = MKWVK_UI_EVENT_CLOSE;   /* (the player's Back: closed, one notice) */
        modui_host_post(&e);
        modui_host_post(&e);
        e.node = 2, e.kind = MKWVK_UI_EVENT_PRESS;   /* (after the close: dropped) */
        modui_host_post(&e);
        modui_frame_begin();
        CHECK(ngot == 1 && got[0].node == 1 && got[0].kind == MKWVK_UI_EVENT_CLOSE && !modui_window_open(d));
        s = frame();
        sf = &s->surfaces[s->nsurfaces - 1];
        CHECK(sf->kind == MKWVK_UI_SURFACE_DEBUG && sf->root == -1 && !by_id(s, "d", 2));
        e.node = 1, e.kind = MKWVK_UI_EVENT_OPEN;   /* (opened again: a new opening, for the renderer's focus) */
        modui_host_post(&e);
        modui_frame_begin();
        s = frame();
        sf = &s->surfaces[s->nsurfaces - 1];
        CHECK(sf->root >= 0 && sf->opened != opened);
        e.node = 2;   /* (an OPEN on anything but a debug page: no event) */
        ngot = 0;
        modui_host_post(&e);
        modui_frame_begin();
        CHECK(ngot == 0);
        d->granted = 0;   /* (its permission taken back: not listed, so no Debug line) */
        modui_permissions_changed();
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_DEBUG) == 0);
        d->granted = 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(commit(d, "[[\"reset\"]]"));
        s = frame();
        CHECK(s && surfaces(s, MKWVK_UI_SURFACE_DEBUG) == 0);
    }

    if (images_and_canvases()) return 1;
    if (windows_and_pointers()) return 1;

    printf("PASS: mods' UI, the host: batches, caps and refusals (%d faults), slots, the HUD, World roots, events, the "
           "snapshot's handoff, images, icons and canvases, windows' places and pointers, a debug page\n", faults);
    return 0;
}
