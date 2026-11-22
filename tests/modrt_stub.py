"""The script runtime's functions host/mods.c calls (host/modapi/modrt.h), and the texture packs' start
(host/texture_packs.h), as a game in which no folder or package is a manifest mod: for the checks that build host/mods.c
without host/modapi/ (tests/mods_build.py copy_host links it beside the host's files for them; tests/test_mods_sizes.py
pastes it). Not a test itself.

MODRT_STUBS is C: put it in a file of its own and link it, or put it ahead of a cut of mods.c (it declares what it defines)."""

MODRT_STUBS = r'''#include <stddef.h>
/* (host/modapi/modrt.h's functions host/mods.c calls, for a build without the script runtime: tests/modrt_stub.py. Nothing
   is a manifest mod: modrt_found finds none, so the loader is never asked anything else) */
char *getenv(const char *name);
int printf(const char *format, ...);
int snprintf(char *s, size_t n, const char *format, ...);
/* (with T_MANIFEST set, a folder with mod.json is the manifest mod "t/<its path>", and what the loader is told of it is
   printed: "listed <id> <granted>", tests/test_mods_list.py trust_file) */
const char *modrt_found(const char *path, const char *rel, int package) {
    (void)path;
    static char ids[16][256];
    static int n;
    if (!getenv("T_MANIFEST") || package || n == 16) return NULL;
    snprintf(ids[n], sizeof ids[n], "t/%s", rel);
    return ids[n++];
}
int modrt_broken(const char *id) { (void)id; return 0; }
void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json) {
    (void)enabled; (void)version_json;
    if (getenv("T_MANIFEST")) printf("listed %s %s\n", id, granted_json ? granted_json : "-");
}
void modrt_resolve(const char *cache_dir) { (void)cache_dir; }
void modrt_hold(const char *id, const char *why) { (void)id; (void)why; }
int modrt_sites_read(const char *path) { (void)path; return 0; }
int modrt_sites_built(const char *id, const char *hash, char *why, size_t cap) {
    (void)id; (void)hash;
    if (cap) why[0] = 0;
    return 1;
}
/* (native source mods, host/modapi/native.c: none built, none loads) */
int modrt_native_read(const char *game_dir) { (void)game_dir; return 0; }
int modrt_native_built(const char *id, const char *hash, char *why, size_t cap) {
    (void)id; (void)hash;
    if (cap) why[0] = 0;
    return 1;
}
int modrt_native_load(const char *id, const char *dir) { (void)id; (void)dir; return 0; }
void modrt_native_begin(void) {}
void modrt_native_set_enabled(const char *id, int on) { (void)id; (void)on; }
int modrt_native_running(const char *id) { (void)id; return 0; }
void modrt_native_note(const char *id, char *out, size_t cap) { (void)id; if (cap) out[0] = 0; }
int modrt_loads(const char *id) { (void)id; return 0; }
int modrt_loads_copy(const char *id, const char *path) { (void)id, (void)path; return 0; }
int modrt_content_root(const char *id, const char *permission, char *out, size_t cap) {
    (void)id; (void)permission;
    if (cap) out[0] = 0;
    return 0;
}
void modrt_start(void) {}
/* (the game's test mode, host/modapi/testing.c: never one here) */
int modrt_tests_on(void) { return 0; }
int modrt_tests_wants(const char *name) { (void)name; return 1; }
int modrt_content(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap) {
    (void)id; (void)romfs_dir; (void)cache_dir; (void)out; (void)cap;
    return 0;
}
int modrt_content_again(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap) {
    (void)id; (void)romfs_dir; (void)cache_dir; (void)out; (void)cap;
    return 0;
}
/* (hot reload, host/modapi/watch.c: HOS_MODS_WATCH read as it does. No thread here: the folders host/mods.c would watch
   are kept for the check to name (modrt_stub_folders), and the function it gives modrt_watch_start is kept for the check
   to call, as the watch's acquire phase would: tests/test_mods_hot.py) */
int strcmp(const char *a, const char *b);
static int stub_dev;   /* (dev mode: --mod-dev or a test run in the game; off here unless modrt_dev_set turns it on) */
int modrt_dev_mode(void) { return stub_dev; }
void modrt_dev_args(int argc, char **argv) { (void)argc; (void)argv; }
void modrt_dev_set(int on) { stub_dev = on != 0; }
int modrt_watch_mode(void) {
    const char *v = getenv("HOS_MODS_WATCH");
    return v && !strcmp(v, "0") ? 0 : v && !strcmp(v, "poll") ? 2 : 1;
}
int modrt_watch_on(void) { return modrt_watch_mode() != 0; }
typedef void ModRtWatchChanged(int list, int root, const char *const *roots, int n);
typedef unsigned long long ModRtWatchShape(const char *root);
ModRtWatchChanged *modrt_stub_changed;
ModRtWatchShape *modrt_stub_shape;
int modrt_watch_start(const char *root, const char *list_file, ModRtWatchChanged *changed, ModRtWatchShape *shape) {
    (void)root; (void)list_file;
    if (!modrt_watch_on()) return 0;
    modrt_stub_changed = changed, modrt_stub_shape = shape;
    return 1;
}
int modrt_stub_folders;
void modrt_watch_content(const char *root, int content_module) { (void)root; (void)content_module; modrt_stub_folders++; }
void modrt_reserve(void) {}
int modrt_added(const char *id) { (void)id; return 0; }
void modrt_gone(const char *id) { (void)id; }
int modrt_can_return(const char *id) { (void)id; return 1; }
int modrt_returned(const char *id) { (void)id; return 1; }
int modrt_package_changed(const char *id) { (void)id; return 0; }
int modrt_needs_restart(const char *id) { (void)id; return 0; }
void modrt_cache_root(const char *cache_dir) { (void)cache_dir; }
void modrt_tab(const char *id, char *detail, size_t detail_cap, char *note, size_t note_cap) {
    (void)id;
    if (detail_cap) detail[0] = 0;
    if (note_cap) note[0] = 0;
}
/* (gpu/vk/modpage.h's types, by name only: mods.c passes them through) */
typedef struct MkwVkModPage MkwVkModPage;
typedef struct MkwVkModSetting MkwVkModSetting;
typedef struct MkwVkModPermission MkwVkModPermission;
int modrt_page(const char *id, struct MkwVkModPage *out) { (void)id; (void)out; return 0; }
int modrt_setting(const char *id, int k, struct MkwVkModSetting *out) { (void)id; (void)k; (void)out; return 0; }
int modrt_setting_set(const char *id, int k, const char *json) { (void)id; (void)k; (void)json; return 0; }
int modrt_permission(const char *id, int k, struct MkwVkModPermission *out) { (void)id; (void)k; (void)out; return 0; }
void modrt_permission_set(const char *id, int k, int on) { (void)id; (void)k; (void)on; }
int modrt_prompt_on(const char *id) { (void)id; return 0; }
/* (the permission prompt: none waits here) */
typedef struct MkwVkModPrompt MkwVkModPrompt;
int modrt_prompt(struct MkwVkModPrompt *out) { (void)out; return 0; }
unsigned modrt_prompt_serial(void) { return 0; }
/* (version 45: the switch of a script mod while the game runs; none here) */
void modrt_files(const char *id) { (void)id; }
int modrt_live(const char *id) { (void)id; return 0; }
void modrt_switch(const char *id, int on) { (void)id; (void)on; }
int modrt_dependents(const char *id, char *out, size_t cap) {
    (void)id;
    if (cap) out[0] = 0;
    return 0;
}
int modrt_restart(const char *id) { (void)id; return 0; }
void modrt_grants_hook(void (*save)(const char *id, const char *granted_json), void (*enable)(const char *id)) {
    (void)save; (void)enable;
}
/* (the system mods, assets/modding/docs/system-mods.md: none in a game built without the script runtime; but a check of host/mods.c's
   side of them names one in T_SYSTEM_MOD, "<id> <on> <legacySwitch or ->", told as the loader would tell it: an "always" one,
   with or without the player's mods, tests/test_mods_list.py system_switch) */
typedef void ModRtSystemAdd(const char *id, const char *path, int on, int required, const char *legacy_switch);
int sscanf(const char *s, const char *format, ...);
static int stub_system(const char *game_dir, ModRtSystemAdd *add) {
    static char id[64], legacy[72];
    int on = 0;
    const char *v = getenv("T_SYSTEM_MOD");
    if (!v || sscanf(v, "%63s %d %71s", id, &on, legacy) != 3) return 0;
    add(id, game_dir, on, 0, strcmp(legacy, "-") ? legacy : NULL);
    return 1;
}
int modrt_system_scan(const char *game_dir, int player_mods, ModRtSystemAdd *add) {
    (void)player_mods;
    return stub_system(game_dir, add);
}
void modrt_control_hook(int (*set)(const char *id, int on)) { (void)set; }
int modrt_system_scan_always(const char *game_dir, ModRtSystemAdd *add) {
    return stub_system(game_dir, add);
}
/* (host/game/phases.h's: the acquire phase's steps added, kept for the check to run as the game's main thread would at each
   frame, modrt_stub_phase_run; tests/test_mods_tab_edits.py) */
#include "game/phases.h"
#define STUB_PHASES 8
static struct { int order; GamePhaseFn fn; void *user; } stub_phases[STUB_PHASES];
int modrt_stub_phases;
int game_phase_add(GamePhase phase, int order, GamePhaseFn fn, void *user) {
    if (phase != GAME_PHASE_ACQUIRE || modrt_stub_phases == STUB_PHASES) return 0;
    int at = modrt_stub_phases++;   /* (in order, ties by the order they were added) */
    while (at > 0 && stub_phases[at - 1].order > order) stub_phases[at] = stub_phases[at - 1], at--;
    stub_phases[at].order = order, stub_phases[at].fn = fn, stub_phases[at].user = user;
    return 1000 + modrt_stub_phases;
}
void game_phase_remove(int handle) { (void)handle; }
int game_phase_on_thread(GamePhase phase) { return phase == GAME_PHASE_ACQUIRE; }
void modrt_stub_phase_run(uint64_t frame) {
    for (int i = 0; i < modrt_stub_phases; i++) stub_phases[i].fn(stub_phases[i].user, frame);
}
/* (host/broker.h's, which mods.c asks to keep the player's yes in mods-trust.json: no broker here, so mods.c writes it) */
int hos_broker_trust_set(const char *id, const char *key, const char *value) { (void)id; (void)key; (void)value; return -1; }
/* (host/texture_packs.h's, which mods.c calls with the manifest mods that load: none here, so it is never called) */
void hos_texture_packs_start(const char *game_dir, const char *cache_dir, const char *const *ids, int n) {
    (void)game_dir; (void)cache_dir; (void)ids; (void)n;
}
/* (host/modapi/recipes.c's, called beside it: never either) */
void modrt_recipes_start(const char *const *ids, int n) {
    (void)ids; (void)n;
}
'''
