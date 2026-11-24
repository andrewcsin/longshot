/* The script runtime (host/modapi/runtime.c, bindings.c, services.c, loader.c, writes.c) with a stub host and a scripted
   game in place of host/modapi/services_game.c, for tests/test_modrt.py. No game: the host's few functions, the frame phases
   (host/game/phases.h) and the game's state are this file's, driven by commands on stdin, one a line:

     grant <perm>...              the grants of the next `run` (default: none)
     heap <bytes>                 the heap limit of the next `run` (default 64 MB)
     run <id> <root> <entry>      a runtime made and its entry run directly (no loader): "run ok" or "run failed <why>";
                                  its global gets __roundtrip(v), __handle(id, gen) and __handleId(h) (the value model)
     found <path> <rel> <0|1>     modrt_found: "found <id>" or "found -"
     listed <id> <0|1> <version json or -> <granted json or ->
     resolve <cache>              modrt_resolve
     reserve                      modrt_reserve, as host/mods.c's start ends (hot_begin): the found and rows arrays
                                  given their places kept from now on
     samemanifest <id>            "samemanifest <id> 1" when the manifest its row's chosen version names
                                  (modrt_loaded_manifest) is the one found now holds (modrt_system_manifest: a system mod's)
     start                        modrt_start: "phases <n>" (callbacks added)
     loads <id>, tab <id>         "loads 0|1", "tab <detail>\t<note>"
     frames <n>                   n game frames: the acquire phase's callbacks in their order (or, after `run`, the events)
     state <mode> [map age time]  game.state (map "-" for none)
     player <present> <life> <maxLife> <rupees> <x> <y> <z>   (present 0: player.state() is null)
     flag <name> <value> [kind]   game.flags (names "sleep:<ms>" wait in native code, on the wall clock but not the CPU,
                                  and "spin:<ms>" spin there, on the CPU: for the budgets); kind: the
                                  game's container, bool, int (the default), enum, uint, float or text
     takes <0|1>                  whether the game takes the writes writes.c lets through (default 1)
     trace                        the writes kept (host/modapi/writes.c), newest first: "trace <mod> <call> <flag>
                                  <before> <value> <status>" each (ok: made after update; later: not in play,
                                  the call returned false), then "trace end"
     remove <feature>             this build lacks the feature
     advance <seconds>            the clock moves on (fault windows)
     noengine                     longshot/net's engine never starts from now on: a connection the mod's grant allows is
                                  refused as "not available" (NetError), so nothing reaches the network (bnet_link_open,
                                  wrapped at the link: tests/test_modrt.py builds with -Wl,--wrap=bnet_link_open)
     heapused                     "heapused <bytes>" of every running mod
     faults                       "faults <id> <total> <stopped 0|1>" for each running mod
     reap                         stopped mods destroyed
     timereap                     the same, timed: "timereap <ns>" on the wall clock
     raw <id>                     the running mod holds raw game data from now on (spec 12.5's rule, which no permission of
                                  this API version can set yet)
     wait                         until no worker has a turn to run (host/modapi/worker.c's pool, real threads), at most
                                  5 s: "idle 1", or "idle 0" when they did not finish (tests/test_mods_together.py)
     readwait                     until longshot/content's reader thread has settled every read (content_read.c), at most
                                  5 s: "readidle 1", or "readidle 0"
     readframes                   frames, 1 ms apart, until the reader thread has been idle for three of them (a reader
                                  that waits for the mods to take its answers goes on), at most 3000: "readframes <n>"
     fileswait                    until longshot/files' reader thread has settled every read (files.c), at most 5 s:
                                  "filesidle 1", or "filesidle 0"
     runcontent <id> <root> <entry>   a content module's runtime (context content) made, its entry run and the runtime
                                  destroyed: "runcontent ok" or "runcontent failed <why>"
     logstorm <n>                 n log lines from this thread and n from another at once ("storm a <i>", "storm b <i>"),
                                  then "logstorm done": each comes out whole (a reader or a decoding thread logs while the
                                  main thread does)
     stopall                      every mod stopped and destroyed: "freed <bytes left on its heap>" each (0 when nothing leaked)
     timeframes <n>               n frames, timed: "timeframes <n> <ns>" (the whole step, host and mods)
     sleepms <ms>                 the wall clock moves on for real (the network engine's threads, longshot/ipc's connections)
     optionsfile <path>           longshot_options.ini's path from now on (hos_options_file: a system mod's legacyOption)

   Audio (host/modapi/audio.c over audio_mix.c, its decoding thread real; tests/test_modrt.py check_audio):

     audiowait                    until no sound file waits to be decoded, at most 5 s: "audioidle 1", or "audioidle 0"
     audiomix <frames>            the mixer's step over that many silent stereo frames (as host/nn_audio.c's): "audiomix
                                  <peak left> <peak right>", in 16-bit counts
     audiousage <id>              what the mod holds: "audiousage <sounds> <voices> <decoded bytes>", or "audiousage none"

   Rules and actors (host/modapi/rules.c and actors.c, over this file's scripted game in place of host/game/rules.c and
   actors.c, whose own checks are tests/test_game_rules.py and test_game_actors.py):

     actor <address> <type> <life|-> <max|-> [x y z]   the scripted game has this actor (added, or its values
                                  changed; at (1.5, 2, -3) unless given); the next frame's poll sees it
     actors <n> <address>         n actors from address on (+0x100 each), on a grid 4 m apart (25 a row, from (0, 0, 0)):
                                  every fifth an Enemy_Octorok or an Enemy_Keese, the rest Npc_Mido and Obj_Pot; life 8 8;
                                  each one's file its type, but a pot's: Obj_Pot_A_01 in the even tens, Obj_Pot_B_01 the odd
     actorfile <address> <file>   the actor's file is that (an `actor` line gives it its type's)
     cost                         each running mod's last frame: "cost <id> <cpu ns> <average ns> <API ns> <calls>
                                  <GC runs>" (ModRtCost), then "costname <id> <name> <ns> <calls>" for each API call by name
     uicost                       each running mod's UI since it was made: "uicost <id> <commits> <ops> <bytes>
                                  <stringify ns> <parse ns> <apply ns>", then "uisnap <builds> <ns> <nodes>" (modui_cost)
     actorgone <address>          it has it no more
     nolife                       this build has no life component (actors.died absent)
     spawnmade <slot> <address>   the spawner's slot made and taken: the actor at that address (an `actor` line lists it)
     spawnend <slot> <why>        the slot ended (GameSpawnWhy's number)
     spawnfull                    the spawner has no slot free from now on
     attachmade <slot>            the attacher's slot made (host/game/attach.c's place: its asks printed, "attachbind ...")
     attachend <slot> <why>       the slot ended (GameAttachWhy's number)
     attachbusy <address>         the game holds that actor bound: not free to attach
     cooproom <0|1>               this game is in a co-op room (modrt_coop_room), or not
     rules                        the table the game was last given: "rules <n>", then "rule <side> <scale|-> <add|->
                                  <min|-> <max|-> <target hash|-> <source|-> <damage min|-> <damage max|->" each
     published                    how many times the game was given a table: "published <n>"

   The frame's writes to actors are printed as they are handed to the game ("actorwrite <id>.<generation> <life|->
   <x,y,z|->", after the frame's update listeners), and the rewards' table when it changes ("rewards <n>", then
   "reward <id> <item>" each).

   The game's moments (host/modapi/game_events.c, over this file's scripted game in place of host/game/watch.c, whose own
   checks are tests/test_game_watch.py): what the runtime asks is printed ("watch maps <0|1>", "watch saves <0|1>",
   "watch flags <n>" each time it changes), and the flags are the `flag` command's (a flag set again takes the new value):

     mapload <from|->             the next poll tells a load begun, leaving that map
     maploaded <map> <from|->     the next poll tells a load ended in that map
     savereq                      the game asks for a save (counted while the saves are watched)
     gamepause <0|1>              the game's pause menu holds the game, or lets it go (game_pause_types: GamePause);
                                  each read of the pause manager is printed, "pause read"

   Storage (host/modapi/storage.c, tests/test_modstore.py):

     user <dir>                   the user folder: <dir>/save/<USER_ID> is the game's save folder, <dir>/modstore the mods'
     attach <id> <version>        modstore_attach, as the loader does before a mod's entry runs ("1.2.3")
     note <what> <slot>           the game's save moment: request, read, written, created, deleted, staged or unstaged
                                  (slot -1 for request)
     flush                        modstore_flush: everything handed to the writer, and waited for (5 s)
     nset <id> <scope> <key> <json|->  modstore_mod_put, a native mod's storage_set (LSN 1.1; - takes the key out): "nset <r>"
     nget <id> <scope> <key>      modstore_mod_get, its storage_get: "nget <r> <json>" ("nget <r> -" with none)

   In a directly run mod each frame calls modstore_frame and modrt_perms_frame first, the Promises settled before frame,
   modstore_fire_loaded and the timers between frame and update, settings.changed and permissions.changed after update
   and modrt_writes_apply after them, as the loader's acquire phase does (host/modapi/loader.c on_frame, on_update).

   Permissions, settings and dev mode (host/modapi/perms.c, settings.c, dev.c; tests/test_modrt.py check_perms):

     prompt                       modrt_prompt: "prompt <serial> <kind> <id> <names,>" or "prompt none"
     answer <serial|cur> <0|1>    modrt_prompt_answer (cur: the serial modrt_prompt gives now); the hooks print
                                  "saved <id> <granted json>" and "enable <id>"
     perm <id> <k>                modrt_permission: "perm <name> <optional> <granted>"
     permset <id> <k> <0|1>       modrt_permission_set (an optional one)
     setting <id> <k>             modrt_setting: "setting <id> <setting> <editable> <default> <value>"
     settingset <id> <k> <json>   modrt_setting_set, as the player: "settingset 0|1"
     reload <id>                  modrt_dev_request, the mod inspector's Reload (dev mode or not): "reload 0|1"
     devmode <0|1>                modrt_dev_set: dev mode on or off, as the game's --mod-dev turns it on

   Hot reload (host/modapi/watch.c over host/mod_watch.c, the system's notices of a real folder; tests/test_modrt.py
   check_watch):

     watchstart <root> <list>     modrt_watch_start: "watchstart 0|1"; what it hands over at the acquire phase is printed
                                  "changed <list> <root> <folder>..." (the folders whose files the start serves)
     watchcontent <folder> <0|1>  modrt_watch_content (a content module's: 1)
     watchstats                   "watchstats <root_notify> <list_notify> <dirs> <notices> <wakeups> <bytes> <folders>"
     echo <word>                  the word printed (a mark between steps)
     sleep <ms>                   the test waits, frames not stepped (the watching thread's quiet time passes)
     hothold <0|1>                modrt_hot_hold: the co-op room's hold
     confined <0|1>               modrt_confined_hook: whether the process is confined (host/hos_main.c's, of the sandbox)
     added <id>                   modrt_added: "added <r>"; gone <id>: modrt_gone; pkgchanged <id>: "pkgchanged <r>"

   The unsafe tier (host/modapi/memory.c and hooks.c, over this file's fake guest memory, RomFS and site slots in place of
   host/hos_mem.c, host/romfs_layers.c and host/game/modsites.c; tests/test_modrt.py check_unsafe):

     part <addr> <size> <kind>    the fake memory has a part there (kind code, readOnly, data, heap, region or system),
                                  zeroed; at most 8
     poke <addr> <hex>            bytes written into the fake memory, as the game would
     peek <addr> <n>              "peek <hex>" of the fake memory
     romfs <dir>                  the dump's RomFS folder (hos_romfs_dir); nothing is a mod's layer until `layer`
     layer <rel> <host> <n> [dir] a mod's layer n serves its file (or folder) at host for the RomFS path rel
                                  (host/romfs_layers.c romfs_add, as host/mods.c index_romfs adds each of a mod's)
     sites <path>                 modrt_sites_read of that mod_sites.txt: "sites <rows>"
     built <id> <hash>            modrt_sites_built: "built 1" or "built 0 <why>"
     visit <slot> <serial|worker> <v>...   the site of that slot reached, its argument values (decimal or 0x hex; a float
                                  as its bits): on the main thread (serial) or as another thread would (worker: recorded,
                                  told at the next frame). "visit <answer> <write-back 0|1> <v>..." of the main thread's;
                                  "visit off" when its slot is off
     slot <k>                     "slot <on> <value bits>": the flag and the value the lifted code reads
     hold <id> <why...>           modrt_hold, as host/mods.c holds back a mod whose sites the game was not built with

   Logs come out as "LOG <level> <text>", one write a line: the reader and the decoding threads log too, and a line made of
   several writes could be cut by theirs (as host/hos_thread.c's own log writes a line at once). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#include "modapi/modrt.h"
#include "modapi/modrt_internal.h"
#include "modcache.h"
#include "romfs_layers.h"
#include "romfs_merge.h"
#include "modapi/storage.h"
#include "modapi/ui.h"
#include "modapi/system_mods.h"   /* (ModRtSystemMod: the table type this test fills) */
#include "game/actors.h"
#include "mod_watch.h"   /* (ModWatchStats: watchstats) */
#include "game/flags.h"
#include "modapi/together.h"
#include "modapi/audio_mix.h"
#include "game/phases.h"
#include "game/rewards.h"
#include "game/skips.h"
#include "game/rules.h"
#include "../gpu/vk/mod_gfx.h"
#include "../gpu/vk/mod_world.h"
#include "modapi/ui_images.h"
/* (host/modapi/gfx_world.c's side for the renderer, as host/rx_backend.c declares it) */
const MkwVkWorldList *modrt_world_take(uint64_t have);
void modrt_world_give(const MkwVkWorldList *list);
/* (host/modapi/gfx.c's side for the renderer, as host/rx_backend.c declares it) */
uint64_t modrt_fx_generation(void);
int modrt_fx_list(MkwVkEffect *out, int cap);
size_t modrt_fx_code(uint32_t id, uint32_t *words, size_t cap);
void modrt_fx_note(uint32_t id, int state, uint32_t gpu_us, const char *why);
#include "game/modsites.h"
#include "game/pause.h"
#include "game/watch.h"

/* ---- the host's ---- */

/* (the unsafe tier's: host/hos_mem.c's parts of guest memory, host/romfs_layers.c and host/nn_fs.c's RomFS, and the site slots
   of host/game/modsites.c, as fakes: `part`, `poke`, `peek`, `romfs`, `visit`, `slot`) */
typedef struct { uint64_t addr, size; int kind; uint8_t *bytes; } FakePart;
static FakePart fake_parts[8];
static int nfake_parts;
int hos_mem_part(uint64_t addr, uint64_t n) {
    if (!n || addr + n < addr) return HOS_MEM_PART_NONE;
    for (int i = 0; i < nfake_parts; i++)
        if (addr >= fake_parts[i].addr && addr + n <= fake_parts[i].addr + fake_parts[i].size) return fake_parts[i].kind;
    return HOS_MEM_PART_NONE;
}
int hos_mem_parts(uint64_t *start, uint64_t *size, int *kind, int cap) {
    int n = 0;
    for (int i = 0; i < nfake_parts; i++) {
        if (fake_parts[i].kind == HOS_MEM_PART_SYSTEM) continue;
        if (n < cap) start[n] = fake_parts[i].addr, size[n] = fake_parts[i].size, kind[n] = fake_parts[i].kind;
        n++;
    }
    return n;
}
static uint8_t *fake_at(uint64_t a) {
    for (int i = 0; i < nfake_parts; i++)
        if (a >= fake_parts[i].addr && a < fake_parts[i].addr + fake_parts[i].size) return fake_parts[i].bytes + (a - fake_parts[i].addr);
    return NULL;
}
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n) { memcpy(dst, fake_at(a), (size_t)n); return 1; }
int hos_mem_copy_in(uint64_t a, const void *src, uint64_t n) { memcpy(fake_at(a), src, (size_t)n); return 1; }
/* (longshot/content's read, host/modapi/content_read.c) the RomFS as the game has it: host/romfs_layers.c's layers (a mod's
   file or folder by `layer`) over the game's folder (`romfs`), and its .zs files read by host/zs.c and zstd's decoder, both
   as they are (tests/test_modrt.py builds them in); the button prompts and the texts serve nothing here. The game's
   language: MODRT_TEST_LANGUAGE, else English (US) */
const char *hos_romfs_dir;
static char romfs_dir[4096];
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key, (void)mod, (void)out, (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key, (void)mod, (void)out, (void)cap; return 0; }
/* (content.c's merged-file step, host/romfs_merge.c, which no check here runs: its makers of a skin, a model and an animation) */
void romfs_merge_assets(const RomfsAssets *makers) { (void)makers; }
const char *hos_game_language(void) { return getenv("MODRT_TEST_LANGUAGE") ? getenv("MODRT_TEST_LANGUAGE") : "en-US"; }
volatile uint8_t hos_modsite_on[HOS_MODSITES];
volatile uint32_t hos_modsite_value[HOS_MODSITES];
static HosModsiteFn site_handler;
static int site_nargs[HOS_MODSITES];
int hos_modsite_define(uint32_t slot, int nargs, const HosModsiteArg *args) {
    (void)args;
    if (slot >= HOS_MODSITES || nargs < 0 || nargs > HOS_MODSITE_ARGS) return 0;
    site_nargs[slot] = nargs;
    return 1;
}
void hos_modsite_handler(HosModsiteFn fn) { site_handler = fn; }
void hos_modsite_enable(uint32_t slot, int on) { if (slot < HOS_MODSITES) hos_modsite_on[slot] = (uint8_t)(on != 0); }
void hos_modsite_value_set(uint32_t slot, float v) {
    if (slot < HOS_MODSITES) memcpy((void *)&hos_modsite_value[slot], &v, 4);
}
static int visit_worker;   /* (`visit ... worker`: game_phase_on_thread answers 0 for it) */

/* (noengine) the network engine kept off: an allowed connection fails before anything is started */
static int no_engine;
struct BNetLink *__real_bnet_link_open(void);
struct BNetLink *__wrap_bnet_link_open(void);
struct BNetLink *__wrap_bnet_link_open(void) { return no_engine ? NULL : __real_bnet_link_open(); }

/* (optionsfile) longshot_options.ini, as host/options_path.c gives it: "" none */
static char options_path[1024];
const char *hos_options_file(void) { return options_path; }

static int64_t offset_ns;
int64_t hos_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec + offset_ns;
}
void hos_log_at(int level, const char *fmt, ...) {
    char line[8192];
    const int n = snprintf(line, sizeof line, "LOG %d ", level);
    va_list a;
    va_start(a, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, a);
    va_end(a);
    strcat(line, "\n");
    fputs(line, stdout);   /* (one write: stdio's lock holds for the whole line) */
    fflush(stdout);
}

static void *log_storm(void *arg) {
    const int n = *(const int *)arg;
    for (int i = 0; i < n; i++) hos_log_at(1, "storm b %d", i);
    return NULL;
}
const char *hos_version(void) { return "v0.9.0-3-gabcdef1 (source 12345678)"; }
const char hos_main_build_id[] = "00112233445566778899AABBCCDDEEFF";

/* (host/nn_fs.c's: the user folder, and the save folder the game mounted) */
const char *hos_user_dir = "user";
static char user_dir[1024] = "user";
int hos_fs_save_root(char *out, size_t cap) {
    snprintf(out, cap, "%s/save/5a3c9e1f0b7d24680000000000000001", user_dir);
    return 1;
}
void hos_fs_save_end(void) {}

/* ---- the frame phases ---- */

static struct { int order; GamePhaseFn fn; void *user; } phases[8];
static int nphases;
int game_phase_add(GamePhase phase, int order, GamePhaseFn fn, void *user) {
    (void)phase;
    if (nphases == 8) return 0;
    int i = nphases++;
    while (i && phases[i - 1].order > order) phases[i] = phases[i - 1], i--;
    phases[i].order = order, phases[i].fn = fn, phases[i].user = user;
    return nphases;
}
void game_phase_remove(int handle) { (void)handle; }
void game_phase_run(GamePhase phase, uint64_t frame) {
    (void)phase;
    for (int i = 0; i < nphases; i++) phases[i].fn(phases[i].user, frame);
}
int game_phase_on_thread(GamePhase phase) { (void)phase; return !visit_worker; }

/* ---- the scripted game (services_game.c's place) ---- */

static lsapi_game_state state;
static char map[64];
static lsapi_player_state player;
static bool player_present;
static struct { char name[64]; int64_t value; char kind[8]; } flags[64];
static int nflags;
static int takes = 1;
static char removed[16][48];
static int nremoved;

int modrt_game_mode(void) { return (int)state.mode; }   /* (game.after's clock: host/modapi/timers.c) */
bool modrt_game_has(lsapi_feature f) {
    for (int i = 0; i < nremoved; i++)
        if (!strcmp(removed[i], lsapi_feature_names[f])) return false;
    return true;
}
lsapi_status lsapi_impl_game_state(lsapi_ctx *ctx, lsapi_game_state *out) {
    (void)ctx;
    *out = state;
    out->frame = modrt_frame_no;
    out->map = (lsapi_str){map, strlen(map)};
    return LSAPI_OK;
}
lsapi_status lsapi_impl_game_flags_get(lsapi_ctx *ctx, lsapi_str name, int64_t *out) {
    if (name.len > 5 && !memcmp(name.ptr, "spin:", 5)) {   /* (CPU time in native code, where the interrupt is not asked) */
        const long ms = atol(name.ptr + 5);
        const int64_t until = modrt_cpu_ns() + (int64_t)ms * 1000000;
        while (modrt_cpu_ns() < until) {}
        *out = ms;
        return LSAPI_OK;
    }
    if (name.len > 6 && !memcmp(name.ptr, "sleep:", 6)) {   /* (a wait in native code: the wall clock's, not the CPU's) */
        const long ms = atol(name.ptr + 6);
        struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
        nanosleep(&ts, NULL);
        *out = ms;
        return LSAPI_OK;
    }
    for (int i = 0; i < nflags; i++)
        if (strlen(flags[i].name) == name.len && !memcmp(flags[i].name, name.ptr, name.len)) {
            *out = flags[i].value;
            return LSAPI_OK;
        }
    modrt_message(ctx, "no flag named \"%.*s\" in this build's name list", (int)name.len, name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}
lsapi_status lsapi_impl_game_flags_has(lsapi_ctx *ctx, lsapi_str name, bool *out) {
    int64_t v;
    *out = lsapi_impl_game_flags_get(ctx, name, &v) == LSAPI_OK;
    ctx->mod->message[0] = 0;
    return LSAPI_OK;
}
lsapi_status lsapi_impl_player_state(lsapi_ctx *ctx, bool *present, lsapi_player_state *out) {
    (void)ctx;
    *present = player_present;
    *out = player;
    out->frame = modrt_frame_no;
    return LSAPI_OK;
}
/* (items: host/modapi/items.c's place. Its queue and the item service have their own checks, tests/test_game_items.py; here
   the namespace only has to exist: a grant is queued and never given, nothing is held, no item event fires) */
static int64_t items_queued;
lsapi_status lsapi_impl_items_grant(lsapi_ctx *ctx, lsapi_str item, const lsapi_grant_options *options,
                                    lsapi_grant_state *out) {
    (void)ctx;
    /* (what the options record brought, for tests/test_modrt.py: the count and the key, "-" left out) */
    printf("GRANT %.*s %lld %.*s\n", (int)item.len, item.ptr, options->has_count ? (long long)options->count : -1LL,
           options->has_key ? (int)options->key.len : 1, options->has_key ? options->key.ptr : "-");
    items_queued++;
    *out = LSAPI_GRANT_STATE_QUEUED;
    return LSAPI_OK;
}
lsapi_status lsapi_impl_items_pending(lsapi_ctx *ctx, int64_t *out) {
    (void)ctx;
    *out = items_queued;
    return LSAPI_OK;
}
lsapi_status lsapi_impl_items_held(lsapi_ctx *ctx, lsapi_str item, bool *present, int64_t *out) {
    (void)ctx, (void)item;
    *present = false, *out = 0;
    return LSAPI_OK;
}
lsapi_status lsapi_impl_items_remove(lsapi_ctx *ctx, lsapi_str item, const lsapi_remove_options *options, bool *out) {
    (void)ctx, (void)item, (void)options;
    *out = false;   /* (nothing held, nothing taken) */
    return LSAPI_OK;
}
void modrt_items_frame(void) {}
/* (host/hos_main.c's queue of map changes, for host/modapi/travel.c: no destination, nothing taken) */
int hos_oot_destination(int index, const char **child, const char **adult) { (void)index, (void)child, (void)adult; return 0; }
int hos_oot_teleport_ask(int index) { (void)index; return 0; }
int hos_oot_age_ask(int adult) { (void)adult; return 0; }
int hos_oot_teleport_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted) {
    (void)ticket, (void)why, (void)why_cap, (void)map, (void)map_cap, (void)accepted;
    return -2;
}
void hos_oot_teleport_cancel(int ticket) { (void)ticket; }
/* (host/modapi/worldstate.c's place: no states here; its own checks are tests/test_mod_world_state.py's) */
lsapi_status lsapi_impl_world_states(lsapi_ctx *ctx, lsapi_str_list *out) { (void)ctx; *out = (lsapi_str_list){NULL, 0}; return LSAPI_OK; }
lsapi_status lsapi_impl_world_state(lsapi_ctx *ctx, lsapi_str name, bool *present, bool *out) {
    (void)ctx, (void)name;
    *present = false, *out = false;
    return LSAPI_OK;
}
lsapi_status lsapi_impl_world_set_state(lsapi_ctx *ctx, lsapi_str name, bool value, bool *out) {
    (void)ctx, (void)name, (void)value;
    *out = false;
    return LSAPI_OK;
}

/* (input and camera: services_input.c's place. The pad, keys, mouse and camera are scripted by commands; what the API
   hands the game is printed, for tests/test_modrt.py: PAD, PRESS, RUMBLE, CAMERA lines) */
static uint64_t frame_no;   /* (the step's frame: the commands' too) */
static ModRtPad pad;
static int pad_read_yet, pad_watching;
static uint64_t pad_watched_at, camera_watched_at;   /* (the frame watching began: the game's next read records) */
static int camera_watching;
static char keys_down[8][24];
static int nkeys_down;
static int input_taken;   /* (the Insert menu or a mod's window has the player's input: "inputtaken 1") */
static double pointer_dx, pointer_dy;
static int camera_live;
static double camera_eye[3], camera_target[3], camera_fov;
bool modrt_input_game_has(lsapi_feature f) { return modrt_game_has(f); }   /* ("remove game.pause": a build without it) */
/* (the game's pause and HUD, host/game/pause.h's place: printed, PAUSE and HUD lines; "pausefail" and "hudfail" make the
   game refuse the next, "nohud" a build that cannot hide it) */
static int pause_fails, hud_fails, hud_absent;
int modrt_game_pause(int on) {
    if (on && pause_fails) {
        pause_fails = 0;
        printf("PAUSE refused\n");
        return 0;
    }
    printf("PAUSE %s\n", on ? "on" : "off");
    return 1;
}
int modrt_game_hud_hidable(void) { return !hud_absent; }
int modrt_game_hud(int on) {
    if (on && hud_fails) {
        hud_fails = 0;
        printf("HUD refused\n");
        return 0;
    }
    printf("HUD %s\n", on ? "hide" : "show");
    return 1;
}
void modrt_game_hud_frame(void) { printf("HUD frame\n"); }
int modrt_game_hud_shown(void) { return 1; }   /* (the game's own HUD, for ui.c's hideWithGame: always shown here) */
static int game_menu_paused;
int game_pause_types(uint32_t *held) {
    printf("pause read\n");
    *held = game_menu_paused ? 1u << GAME_PAUSE_T_GAME : 0;
    return 1;
}
void modrt_game_pad_watch(int on) {
    if (on != pad_watching) printf("PAD watch %d\n", on);
    pad_watching = on;
    pad_watched_at = frame_no;
}
/* (as host/game/pad.c: nothing recorded while not watched, nor before the game's first read after watching began) */
int modrt_game_pad_read(ModRtPad *out) {
    if (!pad_watching || frame_no <= pad_watched_at || !pad_read_yet) return 0;
    *out = pad;
    return 1;
}
void modrt_game_pad_publish(int replace, const ModRtPad *p, uint32_t consume) {
    if (replace)
        printf("PAD publish %d %#x %.2f %.2f %.2f %.2f consume %#x\n", p->connected, p->buttons, p->stick[0], p->stick[1],
               p->stick[2], p->stick[3], consume);
    else
        printf("PAD own consume %#x\n", consume);
}
void modrt_game_pad_press_set(int button, int64_t until_ns) {
    printf("PRESS set %s %s\n", lsapi_pad_button_names[button], until_ns ? "held" : "0");
}
void modrt_game_pointer_hold(int on) { printf("POINTER hold %d\n", on); }
void modrt_game_camera_watch(int on) {
    if (on != camera_watching) printf("CAMERA watch %d\n", on);
    camera_watching = on;
    camera_watched_at = frame_no;
}
void modrt_game_pad_press(int button, int64_t until_ns) {
    printf("PRESS %s %lld\n", lsapi_pad_button_names[button], (long long)((until_ns - hos_now_ns() + 5000000) / 10000000) * 10);
}
/* (the game's keys are no one's while the menu or a mod's window has the input: host/nn_hid.c hos_hid_key reads 0) */
int modrt_game_input_taken(void) { return input_taken; }
int modrt_game_key_down(const char *name) {
    if (!strcmp(name, "Bogus")) return -1;
    if (input_taken) return 0;
    for (int i = 0; i < nkeys_down; i++)
        if (!strcmp(keys_down[i], name)) return 1;
    return 0;
}
void modrt_game_rumble(double strength, int ms) { printf("RUMBLE %.2f %d\n", strength, ms); }
int modrt_game_pointer_take(double *dx, double *dy) {
    *dx = pointer_dx, *dy = pointer_dy;
    pointer_dx = pointer_dy = 0;
    return 1;
}
int modrt_game_camera_read(double eye[3], double target[3], double *fov, int *has_fov) {
    if (!camera_live || !camera_watching || frame_no <= camera_watched_at) return 0;
    memcpy(eye, camera_eye, sizeof camera_eye);
    memcpy(target, camera_target, sizeof camera_target);
    *fov = camera_fov, *has_fov = camera_fov > 0;
    return 1;
}
/* (the view a frame is drawn with: the scripted camera's eye and target, its fov in radians, a 16:9 picture or the ratio
   "aspect" set; the game's matrix only when "cameramatrix" gave one) */
static int camera_has_matrix;
static double camera_rows[3][4], camera_aspect = 16.0 / 9.0;
int modrt_game_camera_view(ModRtView *out) {
    if (!camera_live || !camera_watching || frame_no <= camera_watched_at) return 0;
    memset(out, 0, sizeof *out);
    memcpy(out->eye, camera_eye, sizeof camera_eye);
    memcpy(out->target, camera_target, sizeof camera_target);
    out->fov = camera_fov * (3.14159265358979323846 / 180.0);
    out->aspect = camera_aspect;
    out->has_matrix = camera_has_matrix;
    memcpy(out->rows, camera_rows, sizeof camera_rows);
    return 1;
}
void modrt_game_camera_override(int on, const double eye[3], const double target[3], double fov) {
    if (on) printf("CAMERA on %.2f %.2f %.2f -> %.2f %.2f %.2f fov %.1f\n", eye[0], eye[1], eye[2], target[0], target[1],
                   target[2], fov);
    else printf("CAMERA off\n");
}

/* (rules: host/game/rules.c's place. The table the game was given, kept to be printed) */
static GameLifeRule rules_given[1024];
static int nrules_given, rules_published, life_component = 1;
unsigned game_rules_features(void) { return GAME_RULES_DAMAGE | GAME_RULES_SPAWN; }
int game_rules_life_set(const GameLifeRule *rules, int n) {
    nrules_given = n > 1024 ? 1024 : n;
    if (n > 0) memcpy(rules_given, rules, sizeof *rules * (size_t)nrules_given);
    rules_published++;
    return 1;
}
/* (the game's flag hash, which rules.c names an actor type by: the writes' FNV-1a here, as for the flags) */
uint32_t game_flag_hash(const char *name, size_t n) { return modrt_game_flag_hash(name, n); }

/* (actors: host/game/actors.c's place. The scripted actors, and the list the last poll made of them, with the same
   rules: a new address is spawned, a missing one removed, a life gone to 0 died; handles are slot and generation) */
static struct { uint64_t address; char type[GAME_ACTOR_TYPE], file[GAME_ACTOR_TYPE]; int life, max, lift; float pos[3]; }
    scripted[GAME_ACTORS_MAX];
static int nscripted, actors_on;
static GameActor alist[GAME_ACTORS_MAX];
static int nalist;
static uint32_t agen[GAME_ACTORS_MAX];
static int adead[GAME_ACTORS_MAX];
unsigned game_actors_features(void) {
    return GAME_ACTORS_LIST | GAME_ACTORS_WRITE_POS | GAME_ACTORS_WRITE_ROT | GAME_ACTORS_WRITE_VEL | GAME_ACTORS_WRITE_SHOWN |
           (life_component ? GAME_ACTORS_LIFE : 0);
}
void game_actors_watch(int on) {
    actors_on = on;
    if (!on) nalist = 0;
    printf("actors watch %d\n", on);
}
int game_actors_watching(void) { return actors_on; }
static void scripted_into(GameActor *a, int k) {
    snprintf(a->type, sizeof a->type, "%s", scripted[k].type);
    snprintf(a->file, sizeof a->file, "%s", scripted[k].file);
    a->have = GAME_ACTOR_POS;
    for (int i = 0; i < 3; i++) a->pos[i] = scripted[k].pos[i];
    if (scripted[k].life >= 0 && life_component) a->have |= GAME_ACTOR_HAS_LIFE, a->life = scripted[k].life;
    if (scripted[k].max >= 0 && life_component) a->have |= GAME_ACTOR_HAS_MAX_LIFE, a->max_life = scripted[k].max;
    /* (facing +x, yaw 90: the 3x3 by rows; a physics body's velocity for "Obj_", a model's shown flag; a liftable's state
       when the script gave one, actorlift) */
    static const float yaw90[9] = {0, 0, 1, 0, 1, 0, -1, 0, 0};
    memcpy(a->rot, yaw90, sizeof a->rot);
    a->have |= GAME_ACTOR_ROT | GAME_ACTOR_SHOWN;
    a->shown = 1;
    if (!strncmp(a->type, "Obj_", 4)) a->have |= GAME_ACTOR_VEL, a->vel[0] = 3, a->vel[1] = 4, a->vel[2] = 0;
    a->thrown[0] = a->thrown[1] = a->thrown[2] = 0;
    if (scripted[k].lift >= 0) {
        a->have |= GAME_ACTOR_LIFT, a->lift = scripted[k].lift;
        if (a->lift == GAME_LIFT_THROWN) a->thrown[1] = 6;
    }
}
/* (host/game/actors.c's, for the snapshot's rotation: the same arithmetic) */
void game_rotation_from_angles(double yaw, double pitch, double roll, float m[9]) {
    const double d = 3.14159265358979323846 / 180.0, cy = cos(yaw * d), sy = sin(yaw * d), cp = cos(pitch * d),
                 sp = sin(pitch * d), cr = cos(roll * d), sr = sin(roll * d);
    const double r[9] = {cy * cr - sy * sp * sr, -cy * sr - sy * sp * cr, sy * cp, cp * sr, cp * cr, sp,
                         -sy * cr - cy * sp * sr, sy * sr - cy * sp * cr, cy * cp};
    for (int k = 0; k < 9; k++) m[k] = (float)r[k];
}
int game_rotation_to_angles(const float m[9], double *yaw, double *pitch, double *roll) {
    const double d = 3.14159265358979323846 / 180.0;
    *pitch = asin(m[5]) / d, *yaw = atan2(m[2], m[8]) / d, *roll = atan2(m[3], m[4]) / d;
    return 1;
}
void game_actors_poll(const GameActorsSink *sink, void *user, int64_t frame) {
    for (int i = 0; i < nalist;) {   /* (the removed) */
        int k = 0;
        while (k < nscripted && scripted[k].address != alist[i].address) k++;
        if (k < nscripted) {
            i++;
            continue;
        }
        const GameActor gone_one = alist[i];
        memmove(&alist[i], &alist[i + 1], sizeof *alist * (size_t)(nalist - i - 1));
        memmove(&adead[i], &adead[i + 1], sizeof *adead * (size_t)(nalist - i - 1));
        nalist--;
        if (sink->removed) sink->removed(user, &gone_one);
    }
    static char taken[GAME_ACTORS_MAX + 2];   /* (the slots the list's actors have: a new one takes the lowest free) */
    memset(taken, 0, sizeof taken);
    for (int j = 0; j < nalist; j++)
        if (alist[j].id <= GAME_ACTORS_MAX) taken[alist[j].id] = 1;
    uint32_t slot = 1;
    for (int k = 0; k < nscripted; k++) {   /* (the spawned) */
        int i = 0;
        while (i < nalist && alist[i].address != scripted[k].address) i++;
        if (i < nalist || nalist == GAME_ACTORS_MAX) continue;
        GameActor *a = &alist[nalist];
        memset(a, 0, sizeof *a);
        while (slot <= GAME_ACTORS_MAX && taken[slot]) slot++;
        taken[slot] = 1;
        a->id = slot, a->generation = ++agen[slot - 1], a->address = scripted[k].address, a->first_frame = frame;
        scripted_into(a, k);
        adead[nalist] = (a->have & GAME_ACTOR_HAS_LIFE) && a->life == 0;
        nalist++;
        if (sink->spawned) sink->spawned(user, a);
    }
    for (int i = 0; i < nalist; i++) {   /* (each one's values now, and the died) */
        int k = 0;
        while (k < nscripted && scripted[k].address != alist[i].address) k++;
        const GameActor before = alist[i];
        scripted_into(&alist[i], k);
        if ((before.have & alist[i].have & GAME_ACTOR_LIFT)) {   /* (the liftables' changes, as actors.c's note_lift) */
            const int from = before.lift, to = alist[i].lift;
            if (!GAME_LIFT_BOUND(from) && GAME_LIFT_BOUND(to)) { if (sink->lifted) sink->lifted(user, &alist[i]); }
            else if (to == GAME_LIFT_THROWN && from != GAME_LIFT_THROWN) { if (sink->thrown) sink->thrown(user, &alist[i]); }
            else if (GAME_LIFT_BOUND(from) && !GAME_LIFT_BOUND(to) && sink->dropped)
                sink->dropped(user, &alist[i], to == GAME_LIFT_FELL);
        }
        if (!(alist[i].have & GAME_ACTOR_HAS_LIFE)) continue;
        if (alist[i].life > 0) adead[i] = 0;
        else if (!adead[i]) {
            adead[i] = 1;
            if (sink->died) sink->died(user, &alist[i]);
        }
    }
}
int game_actors_count(void) { return nalist; }
const GameActor *game_actors_at(int i) { return i >= 0 && i < nalist ? &alist[i] : NULL; }
const GameActor *game_actors_find(uint32_t id, uint32_t generation) {
    for (int i = 0; i < nalist; i++)
        if (alist[i].id == id && alist[i].generation == generation) return &alist[i];
    return NULL;
}

/* (actors.damaged: host/game/rules.c's notes' place. "hit <address> <old> <life> <hit> <from: player|other|->" notes one
   for the next take; a hit names its actor by its address here, as the game's names its life component) */
static GameDamage hits[64];
static int nhits, damage_on;
int game_rules_damage_watch(int on) {
    if (on != damage_on) printf("damage watch %d\n", on);
    damage_on = on;
    return 1;
}
int game_rules_damage_watching(void) { return damage_on; }
int game_rules_damage_take(GameDamage *out, int cap) {
    int n = damage_on ? (nhits < cap ? nhits : cap) : 0;
    memcpy(out, hits, sizeof *hits * (size_t)n);
    memmove(hits, hits + n, sizeof *hits * (size_t)(nhits - n));
    nhits = damage_on ? nhits - n : 0;
    return n;
}
const GameActor *game_actors_by_life(uint64_t life_component) {
    for (int i = 0; i < nalist; i++)
        if (alist[i].address == life_component) return &alist[i];
    return NULL;
}
/* (actors.light: an actor whose type starts "Weapon_Bomb" can be lit; each light handed over is printed "light <id>.<gen>") */
int game_actor_can_light(uint32_t id, uint32_t generation) {
    const GameActor *a = game_actors_find(id, generation);
    return a && !strncmp(a->type, "Weapon_Bomb", 11);
}
int game_actors_light(uint32_t id, uint32_t generation) {
    printf("light %u.%u\n", id, generation);
    return 1;
}
void game_actors_lights_frame(void) {}

/* (writes to actors: host/game/actors.c's place. An actor takes a life write while it is listed with a life above 0 and a
   maximum and is not Link; a position write unless its type starts with "Obj_" (no character controller here). The
   writes handed over are printed: "actorwrite <id>.<generation> <life|-> <x,y,z|->") */
int game_actor_can_write(uint32_t id, uint32_t generation, unsigned what) {
    const GameActor *a = game_actors_find(id, generation);
    if (!a) return 0;
    if ((what & GAME_ACTOR_WRITE_LIFE) && (!(a->have & GAME_ACTOR_HAS_LIFE) || !(a->have & GAME_ACTOR_HAS_MAX_LIFE) ||
                                           a->life < 1 || a->max_life < 1 || !strcmp(a->type, "Player")))
        return 0;
    if ((what & GAME_ACTOR_WRITE_POS) && !strncmp(a->type, "Obj_", 4)) return 0;
    /* (rotation and velocity: none for "Npc_" here; shown: none for "Obj_") */
    if ((what & (GAME_ACTOR_WRITE_ROT | GAME_ACTOR_WRITE_VEL)) && !strncmp(a->type, "Npc_", 4)) return 0;
    if ((what & GAME_ACTOR_WRITE_SHOWN) && !strncmp(a->type, "Obj_", 4)) return 0;
    return 1;
}
/* (world.ray and rayAll: host/game/world.c's cast, as the game answers it. No world to ask (-1) until "rayfloor <y>" lays a
   level floor (ground) at that height; "raywater <y>" a water surface, "raycharacter <y> <address>" a level body of
   that listed actor's (a character). A ray that crosses one hits it there, facing up, if its kind is asked and it is not
   the ignored actor's; the hits nearest first, the actor named only when asked (find_actor)) */
#include "game/world.h"
int game_actors_count(void);
const GameActor *game_actors_at(int i);
static int ray_floor_on, ray_water_on, ray_char_on;
static float ray_floor_y, ray_water_y, ray_char_y;
static uint64_t ray_char_actor;
int game_world_cast(const GameRayRequest *r, GameRayHit *out, int max, int find_actor) {
    if (!ray_floor_on) return -1;
    const struct { int on; float y; int kind; uint64_t actor; } planes[] = {
        {ray_char_on, ray_char_y, GAME_RAY_CHARACTER, ray_char_actor},
        {ray_water_on, ray_water_y, GAME_RAY_WATER, 0},
        {1, ray_floor_y, GAME_RAY_GROUND, 0},
    };
    int n = 0;
    for (size_t i = 0; i < sizeof planes / sizeof planes[0] && n < max; i++) {   /* (top down: a ray down meets them so) */
        if (!planes[i].on || !(r->kinds >> planes[i].kind & 1) || (planes[i].actor && planes[i].actor == r->ignore)) continue;
        const float a = r->from[1] - planes[i].y, b = r->to[1] - planes[i].y;
        if (!(a >= 0 && b < 0)) continue;
        const float t = a / (a - b);
        GameRayHit *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->hit = 1;
        for (int k = 0; k < 3; k++) o->position[k] = r->from[k] + (r->to[k] - r->from[k]) * t;
        o->position[1] = planes[i].y, o->normal[1] = 1;
        const float d[3] = {o->position[0] - r->from[0], o->position[1] - r->from[1], o->position[2] - r->from[2]};
        o->distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        o->kind = planes[i].kind;
        o->inside = o->distance < 1e-3f;
        if (find_actor && planes[i].actor)
            for (int k = 0; k < game_actors_count(); k++)
                if (game_actors_at(k)->address == planes[i].actor)
                    o->actor_id = game_actors_at(k)->id, o->actor_generation = game_actors_at(k)->generation;
    }
    return n;
}
/* (the shapes: game_world_shape_cast against the same planes. A shape's bottom below its centre (a sphere's radius, a
   capsule's half height and radius, a box's half height) meets a plane it crosses going down: the hit on the plane under
   the centre, facing up, the centre then the plane plus that; an overlap, a plane within that of the centre) */
int game_world_shape_cast(const GameShapeRequest *r, GameRayHit *out, int max, int find_actor) {
    if (!ray_floor_on) return -1;
    const float below = r->shape == GAME_SHAPE_BOX ? r->half[1] : r->radius + (r->shape == GAME_SHAPE_CAPSULE ? r->half_height : 0);
    const struct { int on; float y; int kind; uint64_t actor; } planes[] = {
        {ray_char_on, ray_char_y, GAME_RAY_CHARACTER, ray_char_actor},
        {ray_water_on, ray_water_y, GAME_RAY_WATER, 0},
        {1, ray_floor_y, GAME_RAY_GROUND, 0},
    };
    int n = 0;
    for (size_t i = 0; i < sizeof planes / sizeof planes[0] && n < max; i++) {
        if (!planes[i].on || !(r->kinds >> planes[i].kind & 1) || (planes[i].actor && planes[i].actor == r->ignore)) continue;
        float t = 0;
        if (r->overlap) {
            if (fabsf(r->from[1] - planes[i].y) > below) continue;
        } else {
            const float a = r->from[1] - below - planes[i].y, b = r->to[1] - below - planes[i].y;
            if (!(a >= 0 && b < 0)) continue;
            t = a / (a - b);
        }
        GameRayHit *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->hit = 1;
        for (int k = 0; k < 3; k++) o->center[k] = r->from[k] + (r->to[k] - r->from[k]) * t;
        if (!r->overlap) o->center[1] = planes[i].y + below;
        memcpy(o->position, o->center, sizeof o->position);
        o->position[1] = planes[i].y, o->normal[1] = 1;
        const float d[3] = {o->center[0] - r->from[0], o->center[1] - r->from[1], o->center[2] - r->from[2]};
        o->distance = r->overlap ? 0 : sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        o->kind = planes[i].kind;
        o->inside = r->overlap || o->distance < 1e-3f;
        if (find_actor && planes[i].actor)
            for (int k = 0; k < game_actors_count(); k++)
                if (game_actors_at(k)->address == planes[i].actor)
                    o->actor_id = game_actors_at(k)->id, o->actor_generation = game_actors_at(k)->generation;
    }
    return n;
}
/* (player.setPosition: Link's actor, 0x4000 while the script says he is present ("player 1 ..."), with a controller;
   "nocontroller" takes it away) */
static int link_no_controller;
uint64_t game_player_actor(void) { return player_present ? 0x4000 : 0; }
uint64_t game_actor_controller(uint64_t actor) { return actor == 0x4000 && !link_no_controller ? 0x4100 : 0; }
/* (Link's life component: his life from the script's "player" line. "lifecopy" makes the game's frame between two
   acquire phases what the game was seen to do (the feature suite's game run, 2026-11-20): first his life component
   copied into PlayerStatus.Life, then his update, where a life write handed over for him is made (step)) */
static int life_copy;
static int32_t link_life;
static int64_t link_life_handed = -1;
int game_actor_life_now(uint64_t actor, int32_t *life) {
    if (actor != 0x4000 || !player_present) return 0;
    *life = link_life;
    return 1;
}
static void game_frame_between(void) {
    if (!life_copy) return;
    for (int i = 0; i < nflags; i++)
        if (!strcmp(flags[i].name, "PlayerStatus.Life")) flags[i].value = link_life;
    if (link_life_handed >= 0) link_life = (int32_t)link_life_handed, link_life_handed = -1;
}
int game_actors_writes(const GameActorWrite *w, int n) {
    for (int i = 0; i < n; i++) {
        if (!w[i].id && w[i].address == 0x4000 && (w[i].what & GAME_ACTOR_WRITE_LIFE)) link_life_handed = w[i].life;
        char life[16] = "-", pos[64] = "-";
        if (w[i].what & GAME_ACTOR_WRITE_LIFE) snprintf(life, sizeof life, "%d", (int)w[i].life);
        if (w[i].what & GAME_ACTOR_WRITE_POS) snprintf(pos, sizeof pos, "%g,%g,%g", w[i].pos[0], w[i].pos[1], w[i].pos[2]);
        char more[160] = "";   /* (the other fields, when given: the rotation's forward column, the velocity, shown) */
        if (w[i].what & GAME_ACTOR_WRITE_ROT)
            snprintf(more + strlen(more), sizeof more - strlen(more), " rot %.2f,%.2f,%.2f", fabs(w[i].rot[2]) < 1e-4 ? 0.0 : w[i].rot[2],
                     fabs(w[i].rot[5]) < 1e-4 ? 0.0 : w[i].rot[5], fabs(w[i].rot[8]) < 1e-4 ? 0.0 : w[i].rot[8]);
        if (w[i].what & GAME_ACTOR_WRITE_VEL)
            snprintf(more + strlen(more), sizeof more - strlen(more), " vel %g,%g,%g", w[i].vel[0], w[i].vel[1], w[i].vel[2]);
        if (w[i].what & GAME_ACTOR_WRITE_SHOWN) snprintf(more + strlen(more), sizeof more - strlen(more), " shown %d", w[i].shown);
        if (!w[i].id) printf("actorwrite @%llx %s %s%s\n", (unsigned long long)w[i].address, life, pos, more);
        else printf("actorwrite %u.%u %s %s%s\n", w[i].id, w[i].generation, life, pos, more);
    }
    return n;
}

/* (spawning: host/game/spawn.c's place. Each slot the runtime asks for is printed, "spawnask <slot> <type> <x,y,z>
   <forward x,z>", and so are its removals and releases ("spawnremove <slot>", "spawnrelease <slot>") and the gate's
   first input when it changes ("spawnplay <0|1>"); the script says what the game made of each slot: "spawnmade <slot>
   <address>" (made and taken: an `actor` line at that address lists it), "spawnend <slot> <why>". "spawnfull" leaves no
   slot free, "cooproom <0|1>" puts the game in a co-op room or out of it) */
#include "game/spawn.h"
static struct { int state; uint64_t actor; GameSpawnWhy why; } sslots[GAME_SPAWN_SLOTS + 1];
static int spawn_full, coop_room, spawn_played = -1;
unsigned game_spawn_features(void) { return GAME_SPAWN_ON; }
int game_spawn_ask(const char *type, const float pos[3], const float rot[9]) {
    if (spawn_full) return 0;
    for (int i = 1; i <= GAME_SPAWN_SLOTS; i++)
        if (!sslots[i].state) {
            sslots[i].state = GAME_SPAWN_WAITING, sslots[i].actor = 0, sslots[i].why = GAME_SPAWN_WHY_NONE;
            printf("spawnask %d %s %g,%g,%g %.2f,%.2f\n", i, type, pos[0], pos[1], pos[2], fabs(rot[2]) < 1e-4 ? 0.0 : rot[2],
                   fabs(rot[8]) < 1e-4 ? 0.0 : rot[8]);
            return i;
        }
    return 0;
}
void game_spawn_remove(int slot) {
    printf("spawnremove %d\n", slot);
    if (sslots[slot].state == GAME_SPAWN_WAITING) sslots[slot].state = GAME_SPAWN_ENDED, sslots[slot].why = GAME_SPAWN_WHY_CANCELLED;
}
GameSpawnState game_spawn_poll(int slot, GameSpawnInfo *out) {
    GameSpawnInfo info = {(GameSpawnState)sslots[slot].state, sslots[slot].why, sslots[slot].actor, 1};
    if (out) *out = info;
    return info.state;
}
void game_spawn_release(int slot) {
    if (sslots[slot].state != GAME_SPAWN_ENDED) return;
    printf("spawnrelease %d\n", slot);
    sslots[slot].state = GAME_SPAWN_NONE;
}
void game_spawn_play(int on) {
    if (on != spawn_played) printf("spawnplay %d\n", on);
    spawn_played = on;
}
int modrt_coop_room(void) { return coop_room; }

/* (attaching: host/game/attach.c's place. Each slot the runtime asks for is printed, "attachbind <slot> <child@>
   <parent@> <bone> <type> <offset x,y,z> <forward x,z>", and so are its undoings ("attachunbind <slot>", "attachforget
   <slot>") and releases ("attachrelease <slot>"); the script says what the game made of each: "attachmade <slot>",
   "attachend <slot> <why>" (GameAttachWhy's number). "attachbusy <address>" makes that actor bound by the game (not free).
   An unbind of a slot asked or made ends it DETACHED at the next frame, as the child's update would) */
#include "game/attach.h"
static struct { int state, unbind; GameAttachWhy why; } aslots[GAME_ATTACH_SLOTS + 1];
static uint64_t attach_busy_at[16];
static int nattach_busy, attach_used;
unsigned game_attach_features(void) { return GAME_ATTACH_ON; }
int game_attach_free(uint64_t child) {
    for (int i = 0; i < nattach_busy; i++)
        if (attach_busy_at[i] == child) return 0;
    return 1;
}
const char *game_attach_why_not(uint64_t child, char *buf, size_t cap) {
    if (game_attach_free(child)) return NULL;
    snprintf(buf, cap, "its ModelBind is bound already (the script's attachbusy)");
    return buf;
}
int game_attach_bone_index(int slot) { return slot >= 1 && slot <= GAME_ATTACH_SLOTS && aslots[slot].state == GAME_ATTACH_MADE ? 7 : -2; }
int game_attach_parent_ok(uint64_t parent) { return parent != 0; }
int game_attach_bind(const GameAttachAsk *a) {
    for (int i = 1; i <= GAME_ATTACH_SLOTS; i++)
        if (!aslots[i].state) {
            aslots[i].state = GAME_ATTACH_ASKED, aslots[i].unbind = 0, aslots[i].why = GAME_ATTACH_WHY_NONE;
            attach_used++;
            printf("attachbind %d @%llx @%llx %s %u %g,%g,%g %.2f,%.2f\n", i, (unsigned long long)a->child,
                   (unsigned long long)a->parent, a->bone, a->type, a->offset[3], a->offset[7], a->offset[11],
                   fabs(a->offset[2]) < 1e-4 ? 0.0 : a->offset[2], fabs(a->offset[10]) < 1e-4 ? 0.0 : a->offset[10]);
            return i;
        }
    return 0;
}
void game_attach_unbind(int slot) {
    if (slot < 1 || slot > GAME_ATTACH_SLOTS || aslots[slot].unbind) return;
    printf("attachunbind %d\n", slot);
    aslots[slot].unbind = 1;
}
void game_attach_forget(int slot) {
    if (slot < 1 || slot > GAME_ATTACH_SLOTS || aslots[slot].state == GAME_ATTACH_ENDED) return;
    printf("attachforget %d\n", slot);
    aslots[slot].state = GAME_ATTACH_ENDED, aslots[slot].why = GAME_ATTACH_WHY_GONE;
}
GameAttachState game_attach_poll(int slot, GameAttachWhy *why) {
    if (slot < 1 || slot > GAME_ATTACH_SLOTS) return GAME_ATTACH_NONE;
    if (why) *why = aslots[slot].why;
    return (GameAttachState)aslots[slot].state;
}
void game_attach_release(int slot) {
    if (slot < 1 || slot > GAME_ATTACH_SLOTS || aslots[slot].state != GAME_ATTACH_ENDED) return;
    printf("attachrelease %d\n", slot);
    aslots[slot].state = GAME_ATTACH_NONE;
    attach_used--;
}
void game_attach_frame(void) {
    for (int i = 1; i <= GAME_ATTACH_SLOTS; i++)
        if (aslots[i].unbind && (aslots[i].state == GAME_ATTACH_ASKED || aslots[i].state == GAME_ATTACH_MADE)) {
            aslots[i].why = aslots[i].state == GAME_ATTACH_ASKED ? GAME_ATTACH_WHY_CANCELLED : GAME_ATTACH_WHY_DETACHED;
            aslots[i].state = GAME_ATTACH_ENDED;
        }
}
int game_attach_busy(void) { return attach_used; }

/* (answers: host/game/queries.c's place. The table each query is given is printed when it changes: "answers <query>
   <n> <id.gen=0|1>..." (the actors by their handle in the scripted list)) */
#include "game/queries.h"
static char answers_last[GAME_QUERY_COUNT][512];
unsigned game_queries_features(void) { return (1u << GAME_QUERY_COUNT) - 1; }
void game_queries_counts(int query, GameQueryCounts *out) {
    (void)query;
    memset(out, 0, sizeof *out);
    out->reached = 5, out->found = 2, out->changed = 1;
}
int game_queries_set(int query, const GameQueryAnswer *a, int n) {
    char line[512];
    int at = snprintf(line, sizeof line, "answers %d %d", query, n);
    for (int i = 0; i < n && at < (int)sizeof line - 32; i++) {
        uint32_t id = 0, gen = 0;
        for (int k = 0; k < nalist; k++)
            if (alist[k].address == a[i].actor) id = alist[k].id, gen = alist[k].generation;
        at += snprintf(line + at, sizeof line - (size_t)at, " %u.%u=%u", id, gen, a[i].value);
    }
    if (strcmp(line, answers_last[query])) printf("%s\n", line);
    snprintf(answers_last[query], sizeof answers_last[query], "%s", line);
    return n;
}

/* (rewards: host/game/rewards.c's place. The table handed over is printed: "rewards <n>", then "reward <id> <item>") */
int game_rewards_set(const GameReward *r, int n) {
    printf("rewards %d\n", n);
    for (int i = 0; i < n; i++) printf("reward %016llx %s\n", (unsigned long long)r[i].id, r[i].item);
    return 1;
}
unsigned game_rewards_given(void) { return 0; }
/* (the gifts' table, printed: "gifts <n>", then "gift <gives> <map or -> <giver or -> <item>") */
int game_gifts_set(const GameGift *g, int n) {
    printf("gifts %d\n", n);
    for (int i = 0; i < n; i++)
        printf("gift %s %s %s %s\n", g[i].gives, g[i].map[0] ? g[i].map : "-", g[i].giver ? "giver" : "-", g[i].item);
    return 1;
}
/* (skips: host/game/skips.c's place. The table handed over is printed: "skips <n>", then "skip <event>") */
int game_skips_set(const char (*names)[GAME_SKIP_NAME], int n) {
    printf("skips %d\n", n);
    for (int i = 0; i < n; i++) printf("skip %s\n", names[i]);
    return 1;
}
/* (an item's name as the game names its actors: host/game/items.c's rule) */
int game_item_name_ok(const char *s, size_t n) {
    if (!n || n > 63) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return 0;
    return 1;
}

/* the writes' game half (host/modapi/writes.c holds the rules): flags by an FNV-1a hash of their names */
uint32_t modrt_game_flag_hash(const char *name, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) h = (h ^ (unsigned char)name[i]) * 16777619u;
    return h;
}
static int flag_by_hash(uint32_t hash) {
    for (int i = 0; i < nflags; i++)
        if (modrt_game_flag_hash(flags[i].name, strlen(flags[i].name)) == hash) return i;
    return -1;
}
int modrt_game_flag_find(uint32_t hash, const char **kind, int64_t *value) {
    const int i = flag_by_hash(hash);
    if (i < 0) return 0;
    *kind = flags[i].kind;
    *value = flags[i].value;
    return 1;
}
int modrt_game_flag_write(uint32_t hash, const char *kind, int64_t value) {
    const int i = flag_by_hash(hash);
    if (i < 0 || !takes || strcmp(kind, flags[i].kind)) return 0;
    flags[i].value = value;
    return 1;
}

/* (the game's moments: host/game/watch.c's place. The map polls tell what the commands queued; the flags are the scripted
   ones, by the writes' hash, read and compared as watch.c does) */
static int w_maps, w_saves, w_requests, w_nq, w_nflags = -1;
static struct { int loaded; char map[64], from[64]; } w_q[16];
static uint32_t w_hash[GAME_WATCH_FLAGS_MAX];
static int64_t w_last[GAME_WATCH_FLAGS_MAX];
static unsigned char w_known[GAME_WATCH_FLAGS_MAX];
void game_watch_maps(int on) {
    if (on != w_maps) printf("watch maps %d\n", on);
    w_maps = on;
}
int game_watch_maps_on(void) { return w_maps; }
void game_watch_maps_poll(const GameMapSink *sink, void *user) {
    for (int i = 0; i < w_nq; i++) {
        if (w_q[i].loaded) sink->loaded(user, w_q[i].map, w_q[i].from);
        else sink->loading(user, w_q[i].from);
    }
    w_nq = 0;
}
void game_watch_saves(int on) {
    if (on != w_saves) printf("watch saves %d\n", on);
    w_saves = on;
    if (!on) w_requests = 0;
}
int game_watch_saves_on(void) { return w_saves; }
void game_watch_note_save(void) {
    if (w_saves) w_requests++;
}
int game_watch_saves_take(void) {
    const int n = w_requests;
    w_requests = 0;
    return n;
}
int game_watch_flag_value(uint32_t hash, int64_t *v) {
    const int i = flag_by_hash(hash);
    if (i < 0) return 0;
    *v = flags[i].value;
    return 1;
}
void game_watch_flags_set(const uint32_t *hashes, int n) {
    uint32_t h[GAME_WATCH_FLAGS_MAX];
    int64_t v[GAME_WATCH_FLAGS_MAX];
    unsigned char k[GAME_WATCH_FLAGS_MAX];
    if (n > GAME_WATCH_FLAGS_MAX) n = GAME_WATCH_FLAGS_MAX;
    for (int i = 0; i < n; i++) {
        h[i] = hashes[i], v[i] = 0, k[i] = 0;
        for (int j = 0; j < (w_nflags > 0 ? w_nflags : 0); j++)
            if (w_hash[j] == hashes[i]) v[i] = w_last[j], k[i] = w_known[j];
    }
    memcpy(w_hash, h, sizeof *h * (size_t)n), memcpy(w_last, v, sizeof *v * (size_t)n), memcpy(w_known, k, (size_t)n);
    if (n != w_nflags) printf("watch flags %d\n", n);
    w_nflags = n;
}
int game_watch_flags_count(void) { return w_nflags > 0 ? w_nflags : 0; }
void game_watch_flags_poll(void (*changed)(void *user, uint32_t hash, int64_t value, int64_t previous), void *user) {
    for (int i = 0; i < w_nflags; i++) {
        int64_t v;
        if (!game_watch_flag_value(w_hash[i], &v)) continue;
        if (w_known[i] && v != w_last[i]) changed(user, w_hash[i], v, w_last[i]);
        w_known[i] = 1, w_last[i] = v;
    }
}

/* ---- test natives on a directly run mod's global ---- */

static JSValue t_roundtrip(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    lsapi_value v;
    if (argc < 1 || !modrt_value_from_js(m, argv[0], &v)) return JS_EXCEPTION;
    static const char *const kinds[] = {"null", "bool", "int", "number", "string", "bytes", "handle", "record", "text"};
    JSValue r = modrt_value_to_js(m, &v), o = JS_NewObject(cx);
    JS_SetPropertyStr(cx, o, "kind", JS_NewString(cx, kinds[v.kind]));
    JS_SetPropertyStr(cx, o, "value", r);
    modrt_value_release(m, &v);
    return o;
}
static JSValue t_handle(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    int32_t id = 0, gen = 0;
    if (argc > 0) JS_ToInt32(cx, &id, argv[0]);
    if (argc > 1) JS_ToInt32(cx, &gen, argv[1]);
    lsapi_value v = {LSAPI_V_HANDLE, {0}};
    v.as.handle.id = (uint32_t)id, v.as.handle.generation = (uint32_t)gen;
    return modrt_value_to_js((ModRt *)JS_GetContextOpaque(cx), &v);
}
static JSValue t_handle_id(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    lsapi_value v;
    if (argc < 1 || !modrt_value_from_js(m, argv[0], &v)) return JS_EXCEPTION;
    char s[64] = "not a handle";
    if (v.kind == LSAPI_V_HANDLE) snprintf(s, sizeof s, "%u:%u", v.as.handle.id, v.as.handle.generation);
    modrt_value_release(m, &v);
    return JS_NewString(cx, s);
}

/* ---- the commands ---- */

static uint32_t grants;
static size_t heap_limit;
static int direct;

static void gone(const ModRt *m) { printf("gone %s: %s\n", m->id, m->stop_why); }

static void step(void) {
    game_frame_between();
    frame_no++;
    if (!direct) {
        game_phase_run(GAME_PHASE_ACQUIRE, frame_no);
        return;
    }
    /* (a direct mod's frame: host/modapi/loader.c's on_frame and on_update, in their order, assets/modding/docs/api-schema.md's
       "The frame's order"; only the start queue is the test's own) */
    modstore_frame();
    modrt_perms_frame();
    modrt_writes_frame();
    modrt_frame_begin((int64_t)frame_no);
    modui_frame_begin();
    modrt_promises_settle();
    const lsapi_frame fe = {(int64_t)frame_no, 1.0 / 60};
    lsapi_fire_game_frame(&fe);
    modstore_fire_loaded();
    modrt_timers_frame(fe.dt);
    lsapi_fire_game_update(&fe);
    modrt_items_frame();
    modrt_actors_frame();
    modrt_spawn_frame();
    modrt_hooks_frame();
    modrt_settings_fire();
    modrt_perms_fire();
    if (modrt_nrunning) modrt_input_frame();   /* (as on_update: none with no mod running) */
    modtogether_frame();
    modui_update_end();
    modrt_writes_apply();
    modrt_actor_writes_flush();
    modrt_attach_frame();
    modrt_memory_apply();
    modrt_audio_frame();
    modrt_rules_frame();
    modrt_dev_frame();
    modrt_game_events_frame();
    modrt_frame_end();
    modrt_reap(gone);
    modrt_input_settle();
    modui_frame_end();
    modrt_world_frame_end();
}

/* (hot reload) the sandbox as host/hos_main.c tells the loader of it: "confined <0|1>" */
static int sandbox_says;
static int sandbox_hook(void) { return sandbox_says; }

/* (hot reload) what the watch hands over at the acquire phase, printed */
static void watch_changed(int list, int root, const char *const *roots, int n) {
    printf("changed %d %d", list, root);
    for (int i = 0; i < n; i++) printf(" %s", roots[i]);
    printf("\n");
    fflush(stdout);
}

static const char *dash(const char *s) { return s && strcmp(s, "-") ? s : NULL; }

/* (longshot) the system mods' table this test trusts (host/modapi/system.c, built with -DMODRT_SYSTEM_TEST): "systrust" adds a
   mod's name and the tree hash the test made of its folder, as a build's host/modapi/system_mods.h does */
static ModRtSystemMod sys_table[8];
static char sys_names[8][64], sys_hashes[8][65];
const ModRtSystemMod *modrt_system_test_table = sys_table;
int modrt_system_test_count;
static char sys_legacy[8][65];
/* (longshot) the table's switches (system_mods.h modrt_system_switch_of): "sysswitch <name> <setting or -> <switch>" */
static char sys_sw[8][3][64];
static int sys_nsw;
const char *modrt_system_test_switch_of(const char *name, const char *setting) {
    for (int i = 0; i < sys_nsw; i++)
        if (!strcmp(sys_sw[i][0], name) && (setting ? !strcmp(sys_sw[i][1], setting) : !strcmp(sys_sw[i][1], "-")))
            return sys_sw[i][2];
    return 0;
}
static void system_added(const char *id, const char *path, int on, int required, const char *legacy_switch) {
    (void)path;
    if (legacy_switch) printf("sysadd %s %d %d %s\n", id, on, required, legacy_switch);
    else printf("sysadd %s %d %d\n", id, on, required);
}
static int control_asked(const char *id, int on) {
    printf("control %s %d\n", id, on);
    return 1;
}

static void grants_saved(const char *id, const char *json) { printf("saved %s %s\n", id, json); }
static void grants_enable(const char *id) { printf("enable %s\n", id); }

/* (the game's test mode, host/modapi/testing.c: `tests <results folder>` gives it this game's part) two destinations, a
   teleport or age switch taken at once (its map the destination's for Link's age: `state`'s, which the test then sets as
   the load's end), and the exit said, not made */
static int tp_ticket, tp_index = -1, tp_age = -1;
static int t_destination(int index, const char **child, const char **adult) {
    static const char *const maps[][2] = {{"FieldA_Child", "FieldA_Adult"}, {"Town", "Town"}};
    if (index < 0 || index >= 2) return 0;
    *child = maps[index][0], *adult = maps[index][1];
    return 1;
}
static int t_teleport(int index) {
    if (index < 0 || index >= 2) return 0;
    tp_index = index, tp_age = -1;
    printf("teleport %d\n", index);
    return ++tp_ticket;
}
static int t_age(int adult) {
    tp_age = adult, tp_index = -1;
    printf("age %s\n", adult ? "adult" : "child");
    return ++tp_ticket;
}
static int t_result(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted) {
    if (ticket != tp_ticket) return -2;
    snprintf(why, why_cap, "%s", "");
    snprintf(map, map_cap, "%s", tp_index >= 0 ? (tp_index ? "Town" : "FieldA_Child") : "");
    *accepted = 1;
    return 1;
}
static void t_quit(int code) { printf("testsquit %d\n", code); }
static const ModRtTestHooks test_hooks = {t_destination, t_teleport, t_age, t_result, t_quit};

static void print_setting(const char *id, const MkwVkModSetting *s) {
    char value[600];
    switch (s->type) {
    case MKWVK_SETTING_TOGGLE: snprintf(value, sizeof value, "%s", s->on ? "true" : "false"); break;
    case MKWVK_SETTING_CHOICE:
    case MKWVK_SETTING_SLIDER:
    case MKWVK_SETTING_NUMBER: snprintf(value, sizeof value, "%.17g", s->number); break;
    case MKWVK_SETTING_KEYBIND: snprintf(value, sizeof value, "%s/%s", s->key, s->pad); break;
    default: snprintf(value, sizeof value, "%s", s->text); break;
    }
    printf("setting %s %s %d %d %s\n", id, s->id, s->editable, s->is_default, value);
}

/* (host/modcache.c's folder, as the test's own: ts.c caches compiled modules in <folder>js/. modcache.c itself needs the
   game's headers; tests/test_modcache.py checks it) */
static char cache_dir[1024];
void modcache_open(const char *dir) { snprintf(cache_dir, sizeof cache_dir, "%s", dir); }
int modcache_path(const char *name, char *path, size_t cap, int make) {
    if (!cache_dir[0] || (size_t)snprintf(path, cap, "%s%s", cache_dir, name) + 8 >= cap) return 0;
    if (make) mkdir(cache_dir, 0755);
    return 1;
}

/* (the control bridge's subscribe mod_log: control_mods.c hands each mod's line to it) */
static void ctl_sink(const char *id, const char *level, const char *text) { (void)id, (void)level, (void)text; }

int main(void) {
    char line[4096];
    setvbuf(stdout, NULL, _IOLBF, 0);
    modrt_grants_hook(grants_saved, grants_enable);
    modrt_control_hook(control_asked);
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char *argv[16];
        int argc = 0;
        for (char *t = strtok(line, " "); t && argc < 16; t = strtok(NULL, " ")) argv[argc++] = t;
        if (!argc) continue;
        const char *c = argv[0];
        if (!strcmp(c, "grant")) {
            for (int i = 1; i < argc; i++)
                for (int p = 1; p < LSAPI_PERM_COUNT; p++)
                    if (!strcmp(argv[i], lsapi_permissions[p].name)) grants |= 1u << p;
        } else if (!strcmp(c, "readwait")) {   /* (longshot/content's read: its reader thread done, at most 5 s) */
            int idle = 0;
            for (int k = 0; k < 500 && !(idle = modrt_content_read_idle()); k++) {
                struct timespec ts = {0, 10000000};
                nanosleep(&ts, NULL);
            }
            printf("readidle %d\n", idle);
        } else if (!strcmp(c, "readframes")) {   /* (frames until the reader is done: one that waits for them goes on) */
            int n = 0;
            for (int idle = 0; n < 3000 && idle < 3; n++) {
                step();
                struct timespec ts = {0, 1000000};
                nanosleep(&ts, NULL);
                idle = modrt_content_read_idle() ? idle + 1 : 0;
            }
            printf("readframes %d\n", n);
        } else if (!strcmp(c, "logstorm") && argc == 2) {
            int n = atoi(argv[1]);
            pthread_t t;
            const int made = !pthread_create(&t, NULL, log_storm, &n);
            for (int i = 0; i < n; i++) hos_log_at(1, "storm a %d", i);
            if (made) pthread_join(t, NULL);
            printf("logstorm done %d\n", made);
        } else if (!strcmp(c, "modcache") && argc == 2) {   /* modcache <folder/>: the game folder's modcache/ (ts.c's cache) */
            modcache_open(argv[1]);
        } else if (!strcmp(c, "heap") && argc == 2) {
            heap_limit = (size_t)strtoull(argv[1], NULL, 10);
        } else if (!strcmp(c, "run") && argc == 4) {
            char why[512] = "";
            direct = 1;
            ModRt *m = modrt_create(argv[1], argv[2], grants, heap_limit, why, sizeof why);
            if (m) {
                JSValue g = JS_GetGlobalObject(m->cx);
                JS_SetPropertyStr(m->cx, g, "__roundtrip", JS_NewCFunction(m->cx, t_roundtrip, "__roundtrip", 1));
                JS_SetPropertyStr(m->cx, g, "__handle", JS_NewCFunction(m->cx, t_handle, "__handle", 2));
                JS_SetPropertyStr(m->cx, g, "__handleId", JS_NewCFunction(m->cx, t_handle_id, "__handleId", 1));
                JS_FreeValue(m->cx, g);
                if (!modrt_run_entry(m, argv[3], why, sizeof why)) modrt_destroy(m), m = NULL;
            }
            if (m) modrt_run_add(m);
            printf(m ? "run ok\n" : "run failed %s\n", why);
        } else if (!strcmp(c, "runcontent") && argc == 4) {   /* (a content module's context, run and destroyed: files.c) */
            char why[512] = "";
            ModRt *m = modrt_create_content(argv[1], argv[2], grants, why, sizeof why);
            const int ok = m && modrt_run_entry(m, argv[3], why, sizeof why);
            if (m) modrt_destroy(m);
            printf(ok ? "runcontent ok\n" : "runcontent failed %s\n", why);
        } else if (!strcmp(c, "fileswait")) {   /* (longshot/files: its reader thread done, at most 5 s) */
            int idle = 0;
            for (int k = 0; k < 500 && !(idle = modrt_files_idle()); k++) {
                struct timespec ts = {0, 10000000};
                nanosleep(&ts, NULL);
            }
            printf("filesidle %d\n", idle);
        } else if (!strcmp(c, "systrust") && (argc == 4 || argc == 5) && modrt_system_test_count < 8) {
            /* systrust <name> <sha256> <flags> [<legacySwitch>] */
            const int k = modrt_system_test_count++;
            snprintf(sys_names[k], sizeof sys_names[k], "%s", argv[1]);
            snprintf(sys_hashes[k], sizeof sys_hashes[k], "%s", argv[2]);
            if (argc == 5) snprintf(sys_legacy[k], sizeof sys_legacy[k], "%s", argv[4]);
            sys_table[k] = (ModRtSystemMod){sys_names[k], sys_hashes[k], (unsigned)atoi(argv[3]), argc == 5 ? sys_legacy[k] : 0};
        } else if (!strcmp(c, "sysswitch") && argc == 4 && sys_nsw < 8) {   /* sysswitch <name> <setting or -> <switch> */
            for (int k = 0; k < 3; k++) snprintf(sys_sw[sys_nsw][k], sizeof sys_sw[sys_nsw][k], "%s", argv[k + 1]);
            sys_nsw++;
        } else if (!strcmp(c, "sysscansafe") && argc == 2) {   /* sysscansafe <game folder>: Safe start's */
            printf("sysscan %d\n", modrt_system_scan_always(argv[1], system_added));
        } else if (!strcmp(c, "sysscan") && argc == 3) {   /* sysscan <game folder> <the player's mods> */
            printf("sysscan %d\n", modrt_system_scan(argv[1], atoi(argv[2]), system_added));
        } else if (!strcmp(c, "append") && argc == 2) {   /* append <file>: a line added to it, as a hand would while the game runs */
            FILE *f = fopen(argv[1], "ab");
            if (f) fputs("// changed\n", f), fclose(f);
        } else if (!strcmp(c, "reserve")) {
            modrt_reserve();
        } else if (!strcmp(c, "samemanifest") && argc == 2) {
            const ModManifest *chosen = modrt_loaded_manifest(argv[1]), *now = modrt_system_manifest(argv[1]);
            printf("samemanifest %s %d\n", argv[1], chosen && chosen == now);
        } else if (!strcmp(c, "issystem") && argc == 2) {
            printf("issystem %s %d\n", argv[1], modrt_is_system(argv[1]));
        } else if (!strcmp(c, "found") && argc == 4) {
            const char *id = modrt_found(argv[1], argv[2], atoi(argv[3]));
            printf("found %s\n", id ? id : "-");
        } else if (!strcmp(c, "listed") && argc == 5) {
            modrt_listed(argv[1], atoi(argv[2]), dash(argv[3]), dash(argv[4]));
        } else if (!strcmp(c, "resolve") && argc == 2) {
            modrt_resolve(argv[1]);
        } else if (!strcmp(c, "start")) {
            modrt_start();
            printf("phases %d\n", nphases);
        } else if (!strcmp(c, "loads") && argc == 2) {
            printf("loads %d\n", modrt_loads(argv[1]));
        } else if (!strcmp(c, "tab") && argc == 2) {
            char detail[512], note[512];
            modrt_tab(argv[1], detail, sizeof detail, note, sizeof note);
            printf("tab %s\t%s\n", detail, note);
        } else if (!strcmp(c, "frames") && argc == 2) {
            for (int i = atoi(argv[1]); i > 0; i--) step();
        } else if (!strcmp(c, "timeframes") && argc == 2) {   /* timeframes <n>: n frames, "timeframes <n> <ns of wall clock>" */
            const int n = atoi(argv[1]);
            struct timespec a, b;
            clock_gettime(CLOCK_MONOTONIC, &a);
            for (int i = n; i > 0; i--) step();
            clock_gettime(CLOCK_MONOTONIC, &b);
            printf("timeframes %d %lld\n", n, (long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
        } else if (!strcmp(c, "state") && argc >= 2) {
            memset(&state, 0, sizeof state);
            for (int i = 0; i < LSAPI_GAME_MODE_COUNT; i++)
                if (!strcmp(argv[1], lsapi_game_mode_names[i])) state.mode = (lsapi_game_mode)i;
            map[0] = 0;
            if (argc > 2 && dash(argv[2])) state.has_map = 1, snprintf(map, sizeof map, "%s", argv[2]);
            if (argc > 3 && dash(argv[3])) state.has_age = 1, state.age = !strcmp(argv[3], "adult") ? LSAPI_AGE_ADULT : LSAPI_AGE_CHILD;
            if (argc > 4 && dash(argv[4])) state.has_time_of_day = 1, state.time_of_day = atof(argv[4]);
        } else if (!strcmp(c, "hit") && argc == 6) {
            if (nhits < 64) {
                GameDamage *d = &hits[nhits++];
                d->target = strtoull(argv[1], NULL, 0), d->old = (uint32_t)atoi(argv[2]);
                d->life = (uint32_t)atoi(argv[3]), d->hit = (uint32_t)atoi(argv[4]);
                d->from = !strcmp(argv[5], "player") ? GAME_RULE_FROM_PLAYER : !strcmp(argv[5], "other") ? GAME_RULE_FROM_OTHER : -1;
            }
        } else if (!strcmp(c, "rayfloor") && argc == 2) {   /* rayfloor <y>: world.ray's floor (game_world_cast above) */
            ray_floor_on = 1, ray_floor_y = (float)atof(argv[1]);
        } else if (!strcmp(c, "raywater") && argc == 2) {   /* raywater <y>: a water surface */
            ray_water_on = 1, ray_water_y = (float)atof(argv[1]);
        } else if (!strcmp(c, "raycharacter") && argc == 3) {   /* raycharacter <y> <address>: a listed actor's body */
            ray_char_on = 1, ray_char_y = (float)atof(argv[1]), ray_char_actor = strtoull(argv[2], NULL, 0);
        } else if (!strcmp(c, "lifecopy") && argc == 1) {
            life_copy = 1;
        } else if (!strcmp(c, "nocontroller") && argc == 1) {
            link_no_controller = 1;
        } else if (!strcmp(c, "player") && argc == 8) {
            memset(&player, 0, sizeof player);
            player_present = atoi(argv[1]) != 0;
            player.life = atoll(argv[2]), player.max_life = atoll(argv[3]), player.rupees = atoll(argv[4]);
            link_life = (int32_t)player.life;
            player.position = (lsapi_vec3){atof(argv[5]), atof(argv[6]), atof(argv[7])};
        } else if (!strcmp(c, "flag") && (argc == 3 || argc == 4)) {
            int i = 0;   /* (a flag set again: its new value, as the game changes it) */
            while (i < nflags && strcmp(flags[i].name, argv[1])) i++;
            if (i == nflags && nflags < 64) nflags++;
            if (i < nflags) {
                snprintf(flags[i].name, sizeof flags[i].name, "%s", argv[1]);
                snprintf(flags[i].kind, sizeof flags[i].kind, "%s", argc == 4 ? argv[3] : "int");
                flags[i].value = atoll(argv[2]);
            }
        } else if (!strcmp(c, "mapload") && argc == 2 && w_nq < 16) {
            w_q[w_nq].loaded = 0, w_q[w_nq].map[0] = 0;
            snprintf(w_q[w_nq++].from, sizeof w_q[0].from, "%s", dash(argv[1]) ? argv[1] : "");
        } else if (!strcmp(c, "maploaded") && argc == 3 && w_nq < 16) {
            w_q[w_nq].loaded = 1;
            snprintf(w_q[w_nq].map, sizeof w_q[0].map, "%s", argv[1]);
            snprintf(w_q[w_nq++].from, sizeof w_q[0].from, "%s", dash(argv[2]) ? argv[2] : "");
        } else if (!strcmp(c, "savereq")) {
            game_watch_note_save();
        } else if (!strcmp(c, "gamepause") && argc == 2) {
            game_menu_paused = atoi(argv[1]) != 0;
        } else if (!strcmp(c, "pad") && argc == 6) {   /* pad <buttons by lsapi_pad_button, hex> lx ly rx ry */
            pad.connected = 1, pad_read_yet = 1;
            pad.buttons = (uint32_t)strtoul(argv[1], NULL, 16);
            for (int i = 0; i < 4; i++) pad.stick[i] = (float)atof(argv[2 + i]);
        } else if (!strcmp(c, "keys")) {   /* keys [name...]: the keys down now */
            nkeys_down = 0;
            for (int i = 1; i < argc && nkeys_down < 8; i++) snprintf(keys_down[nkeys_down++], sizeof keys_down[0], "%s", argv[i]);
        } else if (!strcmp(c, "inputtaken") && argc == 2) {   /* inputtaken 0|1: a window or the menu has the input */
            input_taken = atoi(argv[1]) != 0;
        } else if (!strcmp(c, "pointer") && argc == 3) {
            pointer_dx += atof(argv[1]), pointer_dy += atof(argv[2]);
        } else if (!strcmp(c, "camera") && argc == 8) {   /* camera ex ey ez tx ty tz fov; "nocamera" */
            camera_live = 1;
            for (int i = 0; i < 3; i++) camera_eye[i] = atof(argv[1 + i]), camera_target[i] = atof(argv[4 + i]);
            camera_fov = atof(argv[7]);
        } else if (!strcmp(c, "fx")) {   /* the renderer's view of the screen effects (host/modapi/gfx.c, MkwVkHost 41) */
            MkwVkEffect e[MKWVK_FX_MAX];
            const int n = modrt_fx_list(e, MKWVK_FX_MAX);
            printf("fx gen %llu n %d\n", (unsigned long long)modrt_fx_generation(), n);
            for (int i = 0; i < n; i++) {
                const float *p = (const float *)e[i].params;
                static uint32_t words[1 << 16];
                printf("fx %u %s point %d on %d rev %u bytes %u params %g %g %g %g %g words %zu\n", e[i].id, e[i].mod,
                       e[i].point, e[i].on, e[i].revision, e[i].push_bytes, p[0], p[1], p[2], p[3], p[4],
                       modrt_fx_code(e[i].id, words, 1 << 16));
            }
        } else if (!strcmp(c, "wl")) {   /* the world layer's published list, as the renderer takes it (gfx_world.c) */
            static uint64_t have;   /* (the serial the "renderer" holds: wl takes and gives back as vk_world_layer.cpp does) */
            static const MkwVkWorldList *held;
            const MkwVkWorldList *l = modrt_world_take(have);
            if (l) {
                if (held) modrt_world_give(held);
                held = l, have = l->serial;
            }
            if (!held) printf("wl none\n");
            for (uint32_t i = 0; held && i < held->nitems; i++) {
                const MkwVkWorldItem *it = &held->items[i];
                printf("wi %u kind %d occ %d px %d color %08x bg %08x a %.3f %.3f %.3f b %.3f %.3f %.3f size %g far %g fade %g "
                       "image %u text %.*s\n", i, it->kind, it->occlude, it->pixels, it->color, it->background, it->a[0],
                       it->a[1], it->a[2], it->b[0], it->b[1], it->b[2], it->size, it->far_m, it->fade_m, it->image,
                       (int)it->text_len, held->text + it->text);
            }
            for (uint32_t i = 0; held && i < held->nimages; i++)
                printf("wimg %u state %d %ux%u\n", i, held->images[i].state, held->images[i].w, held->images[i].h);
            if (held) printf("wl serial %llu n %u text %u images %u%s\n", (unsigned long long)held->serial, held->nitems,
                             held->ntext, held->nimages, l ? " new" : "");
        } else if (!strcmp(c, "imgsettle")) {   /* the UI's image thread done (ui_images.c), taken at the next frame */
            modui_images_settle();
        } else if (!strcmp(c, "fxnote") && argc >= 4) {   /* fxnote <id> <state> <us> [why...] */
            char why[300] = "";
            for (int i = 4; i < argc; i++) snprintf(why + strlen(why), sizeof why - strlen(why), "%s%s", i > 4 ? " " : "", argv[i]);
            modrt_fx_note((uint32_t)atoi(argv[1]), atoi(argv[2]), (uint32_t)atoi(argv[3]), why[0] ? why : NULL);
        } else if (!strcmp(c, "recipe") && argc == 3) {   /* recipe <id> <file>: host/modapi/recipes.c on that text */
            FILE *f = fopen(argv[2], "rb");
            char text[8192];
            const size_t k = f ? fread(text, 1, sizeof text, f) : 0;
            if (f) fclose(f);
            const char *mod = NULL;
            printf("recipe taken %d\n", modrt_recipe_read(argv[1], text, k));
            const int level = modrt_gfx_recipe(MKWVK_TARGET_SUN_SHADOW, &mod);
            printf("recipe sunShadow %d %s\n", level, level >= 0 ? mod : "-");
        } else if (!strcmp(c, "upscale") && argc >= 2) {   /* upscale <id> [<file> <name>]...: its upscale recipe (recipes.c) */
            ModRtUpscale u;
            if (!modrt_upscale_recipe(argv[1], &u)) {
                printf("upscale none\n");
            } else {
                printf("upscale %s %s %s scale %d tile %d overlap %d alpha %s patterns %d key %016llx\n", u.url, u.sha256, u.format,
                       u.scale, u.tile, u.overlap, u.alpha, u.npatterns, (unsigned long long)u.key);
                for (int i = 2; i + 1 < argc; i += 2)
                    printf("upmatch %s %s %d\n", argv[i], argv[i + 1], modrt_upscale_match(&u, argv[i], argv[i + 1]));
            }
        } else if (!strcmp(c, "nocamera")) {
            camera_live = 0;
        } else if (!strcmp(c, "cameramatrix") && argc == 13) {   /* the game's view matrix, 12 numbers row by row */
            camera_has_matrix = 1;
            for (int i = 0; i < 12; i++) camera_rows[i / 4][i % 4] = atof(argv[1 + i]);
        } else if (!strcmp(c, "aspect") && argc == 2) {
            camera_aspect = atof(argv[1]);
        } else if (!strcmp(c, "worlds")) {   /* the World roots of the last snapshot: mod, shown, fx, fy, alpha */
            const MkwVkUiSnapshot *snap = modui_host_snapshot();
            for (uint32_t i = 0; snap && i < snap->nsurfaces; i++) {
                const MkwVkUiSurface *sf = &snap->surfaces[i];
                if (sf->kind == MKWVK_UI_SURFACE_WORLD)
                    printf("world %s %d %.3f %.3f %.2f\n", snap->mods[sf->mod].id, sf->visible, sf->fx, sf->fy, sf->alpha);
            }
            printf("worlds end %llu\n", snap ? (unsigned long long)snap->layout : 0ULL);
        } else if (!strcmp(c, "surfaces")) {   /* the last snapshot's surfaces: kind, mod, a window's key */
            static const char *const kinds[] = {"?", "hud", "window", "settings", "world"};
            const MkwVkUiSnapshot *snap = modui_host_snapshot();
            for (uint32_t i = 0; snap && i < snap->nsurfaces; i++) {
                const MkwVkUiSurface *sf = &snap->surfaces[i];
                printf("surface %s %s %s\n", kinds[sf->kind <= 4 ? sf->kind : 0], snap->mods[sf->mod].id,
                       sf->key ? sf->key : "-");
            }
            printf("surfaces end\n");
        } else if (!strcmp(c, "pausefail")) {
            pause_fails = 1;
        } else if (!strcmp(c, "hudfail")) {
            hud_fails = 1;
        } else if (!strcmp(c, "nohud")) {
            hud_absent = 1;
        } else if (!strcmp(c, "takes") && argc == 2) {
            takes = atoi(argv[1]);
        } else if (!strcmp(c, "trace")) {
            ModRtWrite w;
            for (int i = 0; modrt_write_trace(i, &w); i++)
                printf("trace %s %s %s %lld %lld %s\n", w.mod, w.call, w.flag, (long long)w.before, (long long)w.value,
                       w.status == LSAPI_OK ? "ok" : w.status == MODRT_WRITE_LATER ? "later"
                                                   : lsapi_status_names[w.status]);
            printf("trace end\n");
        } else if (!strcmp(c, "remove") && argc == 2 && nremoved < 16) {
            snprintf(removed[nremoved++], sizeof removed[0], "%s", argv[1]);
        } else if (!strcmp(c, "noengine")) {
            no_engine = 1;
        } else if (!strcmp(c, "advance") && argc == 2) {
            offset_ns += (int64_t)(atof(argv[1]) * 1e9);
        } else if (!strcmp(c, "heapused")) {
            for (int i = 0; i < modrt_nrunning; i++) printf("heapused %s %zu\n", modrt_running[i]->id, modrt_running[i]->heap.used);
        } else if (!strcmp(c, "faults")) {
            for (int i = 0; i < modrt_nrunning; i++)
                printf("faults %s %d %d\n", modrt_running[i]->id, modrt_running[i]->faults_total, modrt_running[i]->stopped);
        } else if (!strcmp(c, "prompt")) {
            MkwVkModPrompt pr;
            if (!modrt_prompt(&pr)) {
                printf("prompt none\n");
            } else {
                printf("prompt %u %d %s ", pr.serial, pr.kind, pr.mod_id);
                for (int i = 0; i < pr.count; i++) printf("%s%s", i ? "," : "", pr.names[i]);
                printf("\n");
            }
        } else if (!strcmp(c, "answer") && argc == 3) {
            MkwVkModPrompt pr;
            const uint32_t serial = !strcmp(argv[1], "cur") ? (modrt_prompt(&pr) ? pr.serial : 0)
                                                           : (uint32_t)strtoul(argv[1], NULL, 10);
            modrt_prompt_answer(serial, atoi(argv[2]));
        } else if (!strcmp(c, "perm") && argc == 3) {
            MkwVkModPermission pm;
            if (modrt_permission(argv[1], atoi(argv[2]), &pm)) printf("perm %s %d %d\n", pm.name, pm.optional, pm.granted);
            else printf("perm -\n");
        } else if (!strcmp(c, "permset") && argc == 4) {
            modrt_permission_set(argv[1], atoi(argv[2]), atoi(argv[3]));
        } else if (!strcmp(c, "setting") && argc == 3) {
            MkwVkModSetting s;
            if (modrt_setting(argv[1], atoi(argv[2]), &s)) print_setting(argv[1], &s);
            else printf("setting -\n");
        } else if (!strcmp(c, "settingset") && argc == 4) {
            printf("settingset %d\n", modrt_setting_set(argv[1], atoi(argv[2]), argv[3]));
        } else if (!strcmp(c, "files") && argc == 2) {   /* (host/mods.c: this mod has files the start serves) */
            modrt_files(argv[1]);
        } else if (!strcmp(c, "live") && argc == 2) {
            printf("live %s %d\n", argv[1], modrt_live(argv[1]));
        } else if (!strcmp(c, "switch") && argc == 3) {   /* (the Mods tab's switch, after mods.json has it) */
            modrt_switch(argv[1], atoi(argv[2]));
        } else if (!strcmp(c, "dependents") && argc == 2) {
            char names[256];
            const int n = modrt_dependents(argv[1], names, sizeof names);
            printf("dependents %s %d %s\n", argv[1], n, names);
        } else if (!strcmp(c, "restart") && argc == 2) {
            printf("restart %s %d\n", argv[1], modrt_restart(argv[1]));
        } else if (!strcmp(c, "prompton") && argc == 2) {
            printf("prompton %s %d\n", argv[1], modrt_prompt_on(argv[1]));
        } else if (!strcmp(c, "phases")) {
            printf("phases %d\n", nphases);
        } else if (!strcmp(c, "tests") && argc == 2) {   /* tests <results folder>: the test mode's (HOS_MOD_TESTS is set) */
            modrt_tests_setup(argv[1], &test_hooks);
        } else if (!strcmp(c, "testsargs") && argc == 2) {   /* testsargs <game folder>: the start's modrt_tests_args, its
                                                                 folder from HOS_MOD_TESTS, then the switches it set */
            char *targs[] = {(char *)"modrt_test", NULL};
            modrt_tests_args(1, targs, argv[1], &test_hooks);
            static const char *const names[] = {"HOS_MOD_TESTS", "HOS_MODS", "HOS_MOD_TESTS_ONLY", "HOS_MODS_LIST"};
            for (size_t i = 0; i < sizeof names / sizeof *names; i++)
                printf("testsenv %s %s\n", names[i], getenv(names[i]) ? getenv(names[i]) : "-");
        } else if (!strcmp(c, "page") && argc == 2) {
            MkwVkModPage pg;
            if (modrt_page(argv[1], &pg))
                printf("page %s %d %d %d %d %s\n", argv[1], pg.status, pg.live, pg.can_restart, pg.running, pg.state);
            else printf("page %s -\n", argv[1]);
        } else if (!strcmp(c, "faultstop") && argc == 2) {   /* (as three faults in a minute stop it) */
            for (int i = 0; i < modrt_nrunning; i++)
                if (!strcmp(modrt_running[i]->id, argv[1])) modrt_stop(modrt_running[i], "stopped after 3 faults in a minute; the test's");
        } else if (!strcmp(c, "running")) {
            printf("running");
            for (int i = 0; i < modrt_nrunning; i++) printf(" %s", modrt_running[i]->id);
            printf("\n");
        } else if (!strcmp(c, "reload") && argc == 2) {
            printf("reload %d\n", modrt_dev_request(argv[1]));
        } else if (!strcmp(c, "devmode") && argc == 2) {
            modrt_dev_set(atoi(argv[1]));
        } else if (!strcmp(c, "setenv") && argc == 3) {   /* setenv <name> <value>: the game's environment */
            setenv(argv[1], argv[2], 1);
        } else if (!strcmp(c, "unsetenv") && argc == 2) {
            unsetenv(argv[1]);
        } else if (!strcmp(c, "ctlon")) {   /* (the control bridge on: its mod commands' frame, host/modapi/control_mods.c) */
            modrt_control_start(ctl_sink);
            printf("ctlon %d\n", game_phase_add(GAME_PHASE_ACQUIRE, 40, modrt_control_frame, NULL) != 0);
        } else if (!strcmp(c, "ctlevalon")) {
            printf("evalon %d\n", modrt_control_eval_on());
        } else if (!strcmp(c, "ctlask") && argc == 4) {   /* ctlask <cmd> <mod> <file|->: the bridge's mod_restart/test/eval */
            char *arg = NULL;
            size_t n = 0;
            if (strcmp(argv[3], "-")) {
                FILE *f = fopen(argv[3], "rb");
                if (f) {
                    arg = (char *)calloc(1, 70000);
                    n = arg ? fread(arg, 1, 69999, f) : 0;
                    fclose(f);
                }
            }
            char code[24] = "", why[400] = "";
            const int t = modrt_control_ask(argv[1], argv[2], arg, n, code, sizeof code, why, sizeof why);
            printf("ask %d %s %s\n", t, t ? "-" : code, t ? "-" : why);
            free(arg);
        } else if (!strcmp(c, "ctlwait") && argc == 3) {   /* ctlwait <ticket> <frames>: its reply, frames stepped meanwhile */
            char *json = NULL, code[24] = "", why[400] = "";
            int r = 0;
            for (int k = 0; k <= atoi(argv[2]) && !(r = modrt_control_job(atoi(argv[1]), &json, code, sizeof code, why, sizeof why)); k++)
                step();
            if (r > 0) printf("job 1 {%s}\n", json ? json : "");
            else if (r < 0) printf("job -1 %s %s\n", code, why);
            else printf("job 0\n");
            free(json);
        } else if (!strcmp(c, "ctldrop") && argc == 2) {
            modrt_control_drop(atoi(argv[1]));
        } else if (!strcmp(c, "watchstart") && argc == 3) {
            printf("watchstart %d\n", modrt_watch_start(argv[1], argv[2], watch_changed, NULL));
        } else if (!strcmp(c, "watchcontent") && argc == 3) {
            modrt_watch_content(argv[1], atoi(argv[2]));
        } else if (!strcmp(c, "watchstats") && argc == 1) {
            ModWatchStats st;
            int nf = 0;
            modrt_watch_stats(&st, &nf);
            printf("watchstats %d %d %d %lld %lld %zu %d\n", st.root_notify, st.list_notify, st.dirs, (long long)st.notices,
                   (long long)st.wakeups, st.bytes, nf);
        } else if (!strcmp(c, "sleep") && argc == 2) {
            const long ms = atol(argv[1]);
            struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        } else if (!strcmp(c, "echo") && argc == 2) {   /* echo <word>: a mark in the output */
            printf("%s\n", argv[1]);
        } else if (!strcmp(c, "mkdirs") && argc == 2) {   /* mkdirs <path>: the folder and those above it made */
            char path[1024];
            snprintf(path, sizeof path, "%s", argv[1]);
            for (char *p = path + 1; *p; p++)
                if (*p == '/') *p = 0, mkdir(path, 0755), *p = '/';
            mkdir(path, 0755);
        } else if (!strcmp(c, "rename") && argc == 3) {
            printf("rename %d\n", rename(argv[1], argv[2]) == 0);
        } else if (!strcmp(c, "confined") && argc == 2) {   /* confined <0|1>: what host/hos_main.c's hook says of the sandbox */
            sandbox_says = atoi(argv[1]);
            modrt_confined_hook(sandbox_hook);
        } else if (!strcmp(c, "hothold") && argc == 2) {
            modrt_hot_hold(atoi(argv[1]));
        } else if (!strcmp(c, "added") && argc == 2) {
            printf("added %d\n", modrt_added(argv[1]));
        } else if (!strcmp(c, "gone") && argc == 2) {
            modrt_gone(argv[1]);
        } else if (!strcmp(c, "pkgchanged") && argc == 2) {
            printf("pkgchanged %d\n", modrt_package_changed(argv[1]));
        } else if (!strcmp(c, "user") && argc == 2) {
            snprintf(user_dir, sizeof user_dir, "%s", argv[1]);
            hos_user_dir = user_dir;
        } else if (!strcmp(c, "attach") && argc == 3) {
            unsigned a = 0, b = 0, v = 0;
            sscanf(argv[2], "%u.%u.%u", &a, &b, &v);
            modstore_attach(argv[1], a, b, v);
        } else if (!strcmp(c, "note") && argc == 3) {
            static const char *const whats[] = {"request", "read", "written", "created", "deleted", "staged", "unstaged"};
            for (int i = 0; i < (int)(sizeof whats / sizeof *whats); i++)
                if (!strcmp(argv[1], whats[i])) modstore_note(i, atoi(argv[2]));
        } else if (!strcmp(c, "flush")) {
            modstore_flush(5000000000LL);
            printf("flushed\n");
        } else if (!strcmp(c, "nset") && argc == 5) {
            printf("nset %d\n", modstore_mod_put(argv[1], atoi(argv[2]), argv[3], strcmp(argv[4], "-") ? argv[4] : NULL));
        } else if (!strcmp(c, "nget") && argc == 4) {
            char *json = NULL;
            const int r = modstore_mod_get(argv[1], atoi(argv[2]), argv[3], &json);
            printf("nget %d %s\n", r, json ? json : "-");
            free(json);
        } else if (!strcmp(c, "part") && argc == 4 && nfake_parts < 8) {
            static const char *const kinds[] = {"none", "code", "readOnly", "data", "heap", "region", "system"};
            FakePart *fp = &fake_parts[nfake_parts];
            fp->addr = strtoull(argv[1], NULL, 0), fp->size = strtoull(argv[2], NULL, 0), fp->kind = 0;
            for (int k = 1; k < 7; k++)
                if (!strcmp(argv[3], kinds[k])) fp->kind = k;
            if (fp->kind && fp->size && fp->size <= (1u << 20) && (fp->bytes = (uint8_t *)calloc(1, (size_t)fp->size))) nfake_parts++;
        } else if (!strcmp(c, "poke") && argc == 3) {
            const uint64_t a = strtoull(argv[1], NULL, 0);
            for (size_t k = 0; argv[2][2 * k] && argv[2][2 * k + 1]; k++) {
                uint8_t *at = fake_at(a + k);
                unsigned b = 0;
                sscanf(argv[2] + 2 * k, "%2x", &b);
                if (at) *at = (uint8_t)b;
            }
        } else if (!strcmp(c, "peek") && argc == 3) {
            const uint64_t a = strtoull(argv[1], NULL, 0), n = strtoull(argv[2], NULL, 0);
            printf("peek ");
            for (uint64_t k = 0; k < n; k++) {
                const uint8_t *at = fake_at(a + k);
                printf("%02x", at ? *at : 0);
            }
            printf("\n");
        } else if (!strcmp(c, "romfs") && argc == 2) {
            snprintf(romfs_dir, sizeof romfs_dir, "%s", argv[1]);
            hos_romfs_dir = romfs_dir;
        } else if (!strcmp(c, "layer") && (argc == 4 || (argc == 5 && !strcmp(argv[4], "dir")))) {
            char key[1024];
            romfs_key(argv[1], key, sizeof key);
            printf("layer %d\n", romfs_add(key, argv[2], argv[1], 0, 0, argc == 5, atoi(argv[3])));
        } else if (!strcmp(c, "sites") && argc == 2) {
            printf("sites %d\n", modrt_sites_read(argv[1]));
        } else if (!strcmp(c, "built") && argc == 3) {
            char why[400];
            const int b = modrt_sites_built(argv[1], argv[2], why, sizeof why);
            printf("built %d%s%s\n", b, b ? "" : " ", b ? "" : why);
        } else if (!strcmp(c, "visit") && argc >= 3) {
            HosModsiteVisit v;
            memset(&v, 0, sizeof v);
            v.slot = (uint32_t)atoi(argv[1]);
            v.nargs = v.slot < HOS_MODSITES ? site_nargs[v.slot] : 0;
            for (int k = 3; k < argc && k - 3 < HOS_MODSITE_ARGS; k++) v.v[k - 3] = strtoull(argv[k], NULL, 0);
            if (v.slot >= HOS_MODSITES || !hos_modsite_on[v.slot] || !site_handler) {
                printf("visit off\n");
            } else {
                int wb = 0;
                visit_worker = !strcmp(argv[2], "worker");
                const int answer = site_handler(&v, &wb);
                visit_worker = 0;
                printf("visit %d %d", answer, wb);
                for (int k = 0; k < v.nargs; k++) printf(" %llu", (unsigned long long)v.v[k]);
                printf("\n");
            }
        } else if (!strcmp(c, "hold") && argc >= 3) {
            char why[400] = "";
            for (int k = 2; k < argc; k++)
                snprintf(why + strlen(why), sizeof why - strlen(why), "%s%s", k > 2 ? " " : "", argv[k]);
            modrt_hold(argv[1], why);
        } else if (!strcmp(c, "slot") && argc == 2) {
            const int k = atoi(argv[1]);
            if (k >= 0 && k < HOS_MODSITES) printf("slot %d %u\n", hos_modsite_on[k], (unsigned)hos_modsite_value[k]);
        } else if (!strcmp(c, "raw") && argc == 2) {
            for (int i = 0; i < modrt_nrunning; i++)
                if (!strcmp(modrt_running[i]->id, argv[1])) modrt_running[i]->raw_data = 1;
        } else if (!strcmp(c, "sleepms") && argc == 2) {
            const long ms = atol(argv[1]);
            const struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
            nanosleep(&t, NULL);
        } else if (!strcmp(c, "optionsfile") && argc == 2) {
            snprintf(options_path, sizeof options_path, "%s", argv[1]);
        } else if (!strcmp(c, "wait")) {
            int idle = 0;
            for (int i = 0; i < 5000 && !(idle = modworker_idle()); i++) {
                const struct timespec ms = {0, 1000000};
                nanosleep(&ms, NULL);
            }
            printf("idle %d\n", idle);
        } else if (!strcmp(c, "audiowait")) {
            int idle = 0;
            for (int i = 0; i < 5000 && !(idle = modaudio_idle()); i++) {
                const struct timespec ms = {0, 1000000};
                nanosleep(&ms, NULL);
            }
            printf("audioidle %d\n", idle);
        } else if (!strcmp(c, "audiomix") && argc == 2) {
            static int16_t pcm[2 * MODAUDIO_FRAMES_MAX];
            int n = atoi(argv[1]), peak[2] = {0, 0};
            if (n < 1 || n > MODAUDIO_FRAMES_MAX) n = 240;
            memset(pcm, 0, sizeof pcm);
            modaudio_mix(pcm, n, 2);
            for (int i = 0; i < n; i++)
                for (int k = 0; k < 2; k++) peak[k] = abs(pcm[2 * i + k]) > peak[k] ? abs(pcm[2 * i + k]) : peak[k];
            printf("audiomix %d %d\n", peak[0], peak[1]);
        } else if (!strcmp(c, "audiousage") && argc == 2) {
            ModAudioRef o;
            int sounds = 0, voices = 0;
            size_t bytes = 0;
            if (modaudio_owner_find(argv[1], &o) && modaudio_usage(o, &sounds, &voices, &bytes))
                printf("audiousage %d %d %zu\n", sounds, voices, bytes);
            else
                printf("audiousage none\n");
        } else if (!strcmp(c, "reap")) {
            modrt_reap(gone);
        } else if (!strcmp(c, "timereap")) {   /* the same, timed: "timereap <ns of wall clock>" (a stop the main thread waits on) */
            struct timespec a, b;
            clock_gettime(CLOCK_MONOTONIC, &a);
            modrt_reap(gone);
            clock_gettime(CLOCK_MONOTONIC, &b);
            printf("timereap %lld\n", (long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec));
        } else if (!strcmp(c, "stopall")) {
            for (int i = 0; i < modrt_nrunning; i++) {
                ModRt *m = modrt_running[i];
                ModRtHeap *h = &m->heap;
                /* (the counter outlives the runtime here only to be read: modrt_destroy frees m, so read it first by
                   freeing the runtime's parts by hand, as modrt_destroy does: what together.c holds of it first, then
                   its values as modrt_destroy frees them, then the context) */
                modui_mod_gone(m);   /* (its prompts go in modrt_destroy, below: modrt_perms_gone) */
                modrt_claims_gone(m);
                modtogether_gone(m);
                modrt_watch(m, 0);   /* (off the watchdog's list before its context goes, as modrt_destroy does) */
                modrt_free_values(m);
                JS_FreeContext(m->cx);
                m->cx = NULL;
                JS_FreeRuntime(m->rt);
                m->rt = NULL;
                printf("freed %s %zu\n", m->id, h->used);
                modrt_destroy(m);
            }
            modrt_nrunning = 0;
        } else if (!strcmp(c, "actor") && (argc == 5 || argc == 8)) {
            const uint64_t address = strtoull(argv[1], NULL, 0);
            int k = 0;
            while (k < nscripted && scripted[k].address != address) k++;
            if (k == nscripted && nscripted < GAME_ACTORS_MAX) {
                nscripted++;
                scripted[k].pos[0] = 1.5f, scripted[k].pos[1] = 2.0f, scripted[k].pos[2] = -3.0f;
            }
            if (k < nscripted) {
                scripted[k].address = address;
                snprintf(scripted[k].type, sizeof scripted[k].type, "%s", argv[2]);
                snprintf(scripted[k].file, sizeof scripted[k].file, "%s", argv[2]);   /* (actorfile gives another) */
                scripted[k].life = strcmp(argv[3], "-") ? atoi(argv[3]) : -1;
                scripted[k].max = strcmp(argv[4], "-") ? atoi(argv[4]) : -1;
                if (argc == 8)
                    for (int i = 0; i < 3; i++) scripted[k].pos[i] = (float)atof(argv[5 + i]);
                scripted[k].lift = -1;
            }
        } else if (!strcmp(c, "actorfile") && argc == 3) {   /* (its actor file's name: its type's unless given) */
            const uint64_t address = strtoull(argv[1], NULL, 0);
            for (int k = 0; k < nscripted; k++)
                if (scripted[k].address == address) snprintf(scripted[k].file, sizeof scripted[k].file, "%s", argv[2]);
        } else if (!strcmp(c, "actorlift") && argc == 3) {   /* (a liftable's state: GAME_LIFT_*) */
            const uint64_t address = strtoull(argv[1], NULL, 0);
            for (int k = 0; k < nscripted; k++)
                if (scripted[k].address == address) scripted[k].lift = atoi(argv[2]);
        } else if (!strcmp(c, "actors") && argc == 3) {
            const int n = atoi(argv[1]);
            const uint64_t base = strtoull(argv[2], NULL, 0);
            static const char *const types[] = {"Enemy_Octorok", "Npc_Mido", "Obj_Pot", "Npc_Mido", "Obj_Pot",
                                                "Enemy_Keese", "Obj_Pot", "Npc_Mido", "Obj_Pot", "Npc_Mido"};
            for (int i = 0; i < n && nscripted < GAME_ACTORS_MAX; i++, nscripted++) {
                scripted[nscripted].address = base + 0x100u * (uint64_t)i;
                snprintf(scripted[nscripted].type, sizeof scripted[nscripted].type, "%s", types[i % 10]);
                /* (its file its type's, but the pots': Obj_Pot_A_01 in the even tens, Obj_Pot_B_01 in the odd) */
                snprintf(scripted[nscripted].file, sizeof scripted[nscripted].file, "%s",
                         strcmp(types[i % 10], "Obj_Pot") ? types[i % 10] : (i / 10) % 2 ? "Obj_Pot_B_01" : "Obj_Pot_A_01");
                scripted[nscripted].life = 8, scripted[nscripted].max = 8;
                scripted[nscripted].lift = -1;
                scripted[nscripted].pos[0] = 4.0f * (float)(i % 25), scripted[nscripted].pos[1] = 0;
                scripted[nscripted].pos[2] = 4.0f * (float)(i / 25);
            }
        } else if (!strcmp(c, "cost")) {
            for (int i = 0; i < modrt_nrunning; i++) {
                const ModRt *m = modrt_running[i];
                printf("cost %s %lld %lld %lld %d %d\n", m->id, (long long)m->last_frame_ns, (long long)m->stats.frame_avg_ns,
                       (long long)m->cost.host_ns, m->cost.host_calls, m->cost.gcs);
                for (int k = 0; k < m->cost.nnames; k++)
                    printf("costname %s %s %lld %d\n", m->id, m->cost.names[k].name, (long long)m->cost.names[k].ns,
                           m->cost.names[k].calls);
            }
        } else if (!strcmp(c, "uicost")) {
            for (int i = 0; i < modrt_nrunning; i++) {
                ModUiCost uc;
                if (!modui_cost(modrt_running[i], &uc)) continue;
                printf("uicost %s %lld %lld %lld %lld %lld %lld\n", modrt_running[i]->id, (long long)uc.commits,
                       (long long)uc.ops, (long long)uc.bytes, (long long)uc.stringify_ns, (long long)uc.parse_ns,
                       (long long)uc.apply_ns);
            }
            ModUiCost all;
            modui_cost(NULL, &all);
            printf("uisnap %lld %lld %lld\n", (long long)all.snapshots, (long long)all.snapshot_ns, (long long)all.snapshot_nodes);
        } else if (!strcmp(c, "actorgone") && argc == 2) {
            const uint64_t address = strtoull(argv[1], NULL, 0);
            for (int k = 0; k < nscripted; k++)
                if (scripted[k].address == address) {
                    memmove(&scripted[k], &scripted[k + 1], sizeof *scripted * (size_t)(nscripted - k - 1));
                    nscripted--;
                    break;
                }
        } else if (!strcmp(c, "spawnmade") && argc == 3) {
            const int k = atoi(argv[1]);
            if (k >= 1 && k <= GAME_SPAWN_SLOTS) sslots[k].state = GAME_SPAWN_MADE, sslots[k].actor = strtoull(argv[2], NULL, 0);
        } else if (!strcmp(c, "spawnend") && argc == 3) {
            const int k = atoi(argv[1]);
            if (k >= 1 && k <= GAME_SPAWN_SLOTS) sslots[k].state = GAME_SPAWN_ENDED, sslots[k].why = (GameSpawnWhy)atoi(argv[2]);
        } else if (!strcmp(c, "attachmade") && argc == 2) {
            const int k = atoi(argv[1]);
            if (k >= 1 && k <= GAME_ATTACH_SLOTS) aslots[k].state = GAME_ATTACH_MADE;
        } else if (!strcmp(c, "attachend") && argc == 3) {
            const int k = atoi(argv[1]);
            if (k >= 1 && k <= GAME_ATTACH_SLOTS) aslots[k].state = GAME_ATTACH_ENDED, aslots[k].why = (GameAttachWhy)atoi(argv[2]);
        } else if (!strcmp(c, "attachbusy") && argc == 2) {
            if (nattach_busy < 16) attach_busy_at[nattach_busy++] = strtoull(argv[1], NULL, 0);
        } else if (!strcmp(c, "spawnfull")) {
            spawn_full = 1;
        } else if (!strcmp(c, "cooproom") && argc == 2) {
            coop_room = atoi(argv[1]);
        } else if (!strcmp(c, "nolife")) {
            life_component = 0;
        } else if (!strcmp(c, "rules")) {
            printf("rules %d\n", nrules_given);
            for (int i = 0; i < nrules_given; i++) {
                const GameLifeRule *r = &rules_given[i];
                char f[9][32];
                snprintf(f[0], 32, r->has_scale ? "%g" : "-", r->scale);
                snprintf(f[1], 32, r->has_add ? "%d" : "-", (int)r->add);
                snprintf(f[2], 32, r->has_min ? "%d" : "-", (int)r->min);
                snprintf(f[3], 32, r->has_max ? "%d" : "-", (int)r->max);
                snprintf(f[4], 32, r->has_target ? "%u" : "-", (unsigned)r->target_hash);
                snprintf(f[5], 32, "%s", !r->has_source_kind ? "-" : r->source_kind == GAME_RULE_FROM_PLAYER ? "player" : "other");
                snprintf(f[6], 32, r->has_damage_min ? "%d" : "-", (int)r->damage_min);
                snprintf(f[7], 32, r->has_damage_max ? "%d" : "-", (int)r->damage_max);
                printf("rule %s %s %s %s %s %s %s %s %s\n", r->side == GAME_RULE_TAKEN ? "taken" : r->side == GAME_RULE_SPAWN ? "spawn" : "dealt", f[0], f[1],
                       f[2], f[3], f[4], f[5], f[6], f[7]);
            }
        } else if (!strcmp(c, "published")) {
            printf("published %d\n", rules_published);
        } else {
            printf("unknown command %s\n", c);
        }
        fflush(stdout);
    }
    return 0;
}
