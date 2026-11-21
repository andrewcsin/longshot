/* The game's host of the mods' UI (host/modapi/ui.c) for tests/test_modui_layout.py's layout of real trees: a batch of ops
   (a window's whole tree, as the fake game's game.ui.batch makes it) applied for a mod of its own and the snapshot the
   renderer would get, which the test lays out with gpu/vk/modui_layout.cpp. Built with ui.c, mod_json.c and the images'
   files as tests/test_modui.py builds them (MODUI_NO_JS: the script's side needs a QuickJS context); the game's services
   ui.c reads (the camera, the actors, the HUD's state, a mod's files) are none here: a window needs none. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modapi/modrt_internal.h"
#include "modapi/ui.h"

static char last_fault[512];
void modrt_fault(ModRt *m, const char *where, const char *what) {
    (void)m;
    snprintf(last_fault, sizeof last_fault, "%s: %s", where, what);
}
void hos_log_at(int level, const char *fmt, ...) { (void)level, (void)fmt; }
int64_t hos_now_ns(void) { return 0; }
ModRt **modrt_running;
int modrt_nrunning;
int modrt_camera_project(const double w[3], ModRtProjected *out) {
    (void)w;
    memset(out, 0, sizeof *out);
    return 0;
}
int modrt_game_hud_shown(void) { return 1; }
const char *modrt_camera_view_said(void) { return "none in the test"; }
int modrt_actor_position(uint32_t id, uint32_t generation, double out[3]) {
    (void)id, (void)generation, (void)out;
    return 0;
}
char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap) {
    (void)root, (void)max, (void)len;
    snprintf(why, why_cap, "%s: no files in this test", rel);
    return NULL;
}

static ModRt *mod;
static ModRt *run[1];

/* The snapshot of one mod ("test/layout") that committed batch (len bytes of JSON) as its first: NULL and why when the
   host refused it. The mod of an earlier call is gone first (its tree with it) */
const MkwVkUiSnapshot *layout_host_apply(const char *batch, size_t len, char *why, size_t why_cap) {
    if (mod) {
        modrt_nrunning = 0;
        modui_mod_gone(mod);
        modui_frame_end();
        free(mod->id), free(mod);
    }
    mod = (ModRt *)calloc(1, sizeof *mod);
    mod->id = strdup("test/layout");
    mod->granted = 1u << LSAPI_PERM_UI_HUD | 1u << LSAPI_PERM_UI_WINDOW | 1u << LSAPI_PERM_UI_SETTINGS;
    run[0] = mod, modrt_running = run, modrt_nrunning = 1;
    last_fault[0] = 0;
    if (!modui_commit_json(mod, batch, len, why, why_cap)) {
        if (!why[0]) snprintf(why, why_cap, "%s", last_fault);
        return NULL;
    }
    modui_frame_end();
    return modui_host_snapshot();
}
