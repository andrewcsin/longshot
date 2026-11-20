/* Script mods in the game: their loader (host/modapi/loader.c), as host/mods.c sees it. The runtime under it is
   host/modapi/runtime.c (one QuickJS-ng runtime per mod, its budgets and faults) and host/modapi/bindings.c (the adapter
   between QuickJS and the generated API, host/modapi/longshot_api.h); the services the API calls are
   host/modapi/services.c. What a mod author meets is docs/modding/scripting.md; how the pieces fit, docs/modding/api-schema.md.

   A manifest mod is a folder with mod.json, or a package (.lsmod, or a .zip with mod.json at its root), anywhere host/mods.c
   looks for mods (Modding API spec 5.5). host/mods.c finds them while it walks the mods folder and gives each a row of the
   Mods tab under the manifest's id; mods.json says which are on and in which order, as for every other mod. Then:

     1. the resolver (host/mod_resolve.c) decides which of the enabled ones load, against this Longshot, its API version, the
        game's build and the features this game has (spec 5.3, 14.1);
     2. of those, a mod with a script starts only when the player granted every permission its manifest requires, kept in
        mods.json as the mod's "granted" list (spec 12.4). The game's own prompt that asks for them is a later piece: until
        it exists, a mod that waits for a grant stays off, and the log and the Mods tab say which permissions are missing;
     3. a package that starts is unpacked into <game>/modcache/packages/<sha256> (host/mod_archive.c, every check of 5.5);
     4. at the first acquire phase (host/game/phases.h) after the start, on the game's main thread, each mod that starts
        gets its own runtime, in load order, and its entry module runs.

   With no manifest mod, none of this is reached: no runtime, no thread, no modcache folder, and no log line of its own
   (docs/dev/reference/parity-gates.md, gate 5). */
#pragma once
#include <stddef.h>

#include "../../gpu/vk/modpage.h"   /* (the Mods tab's page, the prompt and the dev overlay: MkwVkHost version 36) */

#ifdef __cplusplus
extern "C" {
#endif

/* host/mods.c, walking the mods folder: path (UTF-8) is a folder holding mod.json (package 0), or a .lsmod or .zip file
   (package 1); rel is its place under the mods folder, '/' between folders. Reads its manifest (from the archive's index for a
   package: nothing is unpacked here). Returns the mod's id, the loader's own copy (valid for the run): the manifest's, or
   "local/<rel>" for a folder or a .lsmod whose mod.json cannot be read, and for a folder that is not where its id goes (a
   folder in a folder must be at <owner>/<name> of its id, as the launcher installs mods/<owner>/<name>/; one directly in
   the mods folder may hold any id): it never loads; the log and the Mods tab say why.
   NULL for a .zip with no mod.json at its root, which is not the loader's (an emulator mod's plain .zip) */
const char *modrt_found(const char *path, const char *rel, int package);

/* (longshot) The system mods (docs/modding/system-mods.md, host/modapi/system.c): those of the table this build compiled in
   (host/modapi/system_mods.h) that are installed in <game_dir>system_mods/<name>/, each checked against the build's hash
   of its files; add() is told of each one there, trusted or refused (its id "system/<name>", its folder, whether its manifest
   has it on by default and whether the player may switch it off), in the table's order. player_mods: the mods of the
   player's found in the mods folder; with none, only a system mod that loads in a game with no mods ("always") is looked
   at, and with no such mod nothing is read. A folder there that is not in the table is named in the log and never read.
   Returns how many add() was told of. Before modrt_listed */
int modrt_system_scan(const char *game_dir, int player_mods,
                      void (*add)(const char *id, const char *path, int on, int required));
/* (longshot) Safe start's (HOS_NO_MODS=1): modrt_system_scan for the Discord status's system mods alone ("with-presence",
   while HOS_DISCORD lets it run), none other and none of the player's; a folder no build installed is not even named */
int modrt_system_scan_presence(const char *game_dir, void (*add)(const char *id, const char *path, int on, int required));
/* (longshot) 1 when the id is a system mod's that the build's table trusts (any thread, after modrt_system_scan) */
int modrt_is_system(const char *id);

/* 1 when the mod.json modrt_found read for this id cannot be read (the id is then "local/<rel>"; host/mods.c serves its
   romfs folder as an emulator mod's). 0 for a folder that is not where its id goes: it is refused whole, romfs too */
int modrt_broken(const char *id);

/* Each row modrt_found gave, in the Mods tab's order (mods.json's, then the mods it does not name): whether it is on, and its
   entry's "version" (the pinned version) and "granted" values as mods.json has them (JSON text; NULL when the entry has
   none) */
void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json);

/* (longshot, the unsafe tier) A mod the resolver is not to load this start, whatever its switch: on, its code is not what the
   game was built with (its sites.toml: "waits for a build"), or the build could not place it ("not available for your game
   version"). why is what the Mods tab and the log say. Before modrt_resolve */
void modrt_hold(const char *id, const char *why);

/* Decides what loads and what starts (steps 1 to 3 above) and logs each mod's outcome. cache_dir: the game's modcache folder
   (UTF-8), made only when a package is unpacked */
void modrt_resolve(const char *cache_dir);

/* (longshot, the unsafe tier: host/modapi/hooks.c) The game folder's mod_sites.txt (path, UTF-8), read once: the mods' own
   sites the game was built with (nx2/mod_sites.py). How many lines were kept; 0 with no file. host/mods.c calls it only when
   a manifest mod has a sites.toml */
int modrt_sites_read(const char *path);
/* Whether the game was built with every site of the mod's sites.toml as it is now (hash: host/mods.c's code hash of it):
   1; 0 with why ("waits for a build: ...", "not available for your game version: ...") */
int modrt_sites_built(const char *id, const char *hash, char *why, size_t cap);

/* (longshot, the unsafe tier: host/modapi/native.c, native source mods; spec 8.6) The game folder's native_mods.txt (game_dir
   ends with a separator), read once: the libraries the build made (nx2/native_mods.py). How many lines were kept; 0 with no
   file. host/mods.c calls it only when a manifest mod has a native/ folder */
int modrt_native_read(const char *game_dir);
/* Whether the build made the mod's library from its code as it is now (hash: host/mods.c's code hash): 1; 0 with why ("waits
   for a build: ...", "its native code did not compile: <the compiler's first lines>") */
int modrt_native_built(const char *id, const char *hash, char *why, size_t cap);
/* A mod the resolver loads: its library opened and its entry called (dir: its folder). 1 when it started; 0 with the log and
   the Mods tab saying why, and the mod refused whole (modrt_refuse) */
int modrt_native_load(const char *id, const char *dir);
/* After the loads: the frame phases and the exit's shutdown callbacks, once, when a native mod started */
void modrt_native_begin(void);
/* The mod's switch in the game: off, its callbacks are no longer called (its library stays); on, they are again */
void modrt_native_set_enabled(const char *id, int on);
/* 1 when its native code started and is switched on */
int modrt_native_running(const char *id);

/* The mod's note for its Mods tab row about the named sites (host/modapi/native.c): where it asked to answer and another
   does ("" with none) */
void modrt_native_note(const char *id, char *out, size_t cap);

/* (longshot) A mod the resolver loads, refused after it decided (its native code did not start): it does not start, its
   script included, and the Mods tab says why */
void modrt_refuse(const char *id, const char *why);

/* 1 when the resolver loads this mod (with a script or without one: its files are served as an emulator mod's are) */
int modrt_loads(const char *id);

/* (longshot) The folder a loading mod's files are read from (UTF-8; a package unpacked now if it was not), when its manifest
   lists `permission` and, for a mod with a script, it was granted what it needs: 1, else 0. host/texture_packs.c asks it for
   "gfx.textures" */
int modrt_content_root(const char *id, const char *permission, char *out, size_t cap);

/* (longshot) Render-target recipes (host/modapi/recipes.c): host/mods.c, beside the texture packs, with the manifest mods
   that load in the Mods tab's order: each that lists "gfx.textures" and has a recipe.json is read (a later one wins a
   target). modrt_recipe_read takes one recipe's text (tests). modrt_gfx_recipe is MkwVkHost version 36's gfx_recipe: a
   target's size (gpu/vk/mod_gfx.h), or -1 */
void modrt_recipes_start(const char *const *ids, int n);
int modrt_recipe_read(const char *id, const char *text, size_t len);
int modrt_gfx_recipe(int target, const char **mod);

/* (longshot) Upscale recipes (host/modapi/recipes.c, the Modding API spec's 6.3): a recipe.json's "upscale", the model a
   runner of the launcher's applies to the player's own textures (its address, its SHA-256 and its weight-only format), the
   scale, the runner's settings and which textures, by name. The game runs no model: host/texture_packs.c writes the job
   (modcache/upscale/<owner>__<name>/<key>/job.json, the textures the patterns name in the player's index) and uses the
   runner's results there (textures/, as a pack's, once done.json says the job's key) under the mod's own textures.
   docs/modding/textures.md#upscale-recipes. modrt_upscale_recipe: mod id's, read by modrt_recipes_start (1), or 0 with none.
   modrt_upscale_match: whether a texture (file its RomFS path, ".bntx.zs" and all; name) is one the recipe names */
typedef struct ModRtUpscale {
    const char *url, *sha256, *format;   /* the model: https address, 64 lowercase hex digits, "onnx" or "safetensors" */
    int scale;                           /* 2, 3 or 4 */
    int tile, overlap;                   /* the runner's tiles (px a side, 64 to 2048) and their overlap (0 to 128) */
    const char *alpha;                   /* the alpha channel: "model" (through the model), "separate" (upscaled apart), "keep" */
    int npatterns;
    const char *const *patterns;         /* globs (* ?, any case) of a name, or of <file>/<name> with a '/' */
    uint64_t key;                        /* all of it as one number (FNV-1a 64): the job's folder, done.json's "key" */
} ModRtUpscale;
int modrt_upscale_recipe(const char *id, ModRtUpscale *out);
int modrt_upscale_match(const ModRtUpscale *u, const char *file, const char *name);

/* (longshot) The content stage of one loading mod (host/modapi/content.c; spec 6.2), called by host/mods.c in the list's
   order before it indexes the mods' files: its content module (mod.json's "content") run once (or its plan kept from a start
   with the same script files), and the files made of it in cache_dir/content/<key>/ (patches/, packs/, romfs/). 1 with that
   folder in out, which mods.c serves as the mod's own; 0 when it has no content module, was not granted content.add, or the
   module failed (logged). romfs_dir: the game's RomFS (its text archives and tables are named by the outputs) */
int modrt_content(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap);

/* (longshot) Dev mode's rebuild (host/mods.c hos_mods_hot): the content stage run again for a mod whose files changed while
   the game runs, as modrt_content, for a mod that loads at this start and was granted content.add, whatever its runtime
   does now; its declarations replace the start's (modrt_content_resolve) */
int modrt_content_again(const char *id, const char *romfs_dir, const char *cache_dir, char *out, size_t cap);

/* (longshot) Dev mode (HOS_MODS_DEV=1, host/modapi/dev.c): 1 when it is on */
int modrt_dev_mode(void);

/* ---- (longshot) hot reload, every player's (host/modapi/watch.c; spec 7.6): the mods folder and mods.json watched while
   the game runs ---- */

/* 1 unless HOS_MODS_WATCH=0 (the A/B switch); modrt_watch_mode: 0 off, 1 the system's notices, 2 walked (=poll) */
int modrt_watch_on(void);
int modrt_watch_mode(void);
/* What changed, once quiet, at the acquire phase on the main thread: list, mods.json may have changed; root, the mods
   folder's mods may have (one made, moved, removed; a manifest, code or package changed); roots, the folders of mods whose
   files the start serves that changed (their romfs, patches or content module) */
typedef void ModRtWatchChanged(int list, int root, const char *const *roots, int n);
/* Where no notices can be had: the mods folder's shape as one number (its mods, their manifests, code and packages), on
   the watching thread, so a change of it can be told without one */
typedef unsigned long long ModRtWatchShape(const char *root);
/* host/mods.c at the end of its start, with a mod found: root (the mods folder) and list_file (mods.json) watched, the
   thread made and the acquire phase added. 0 with the watching off, or when it cannot be */
int modrt_watch_start(const char *root, const char *list_file, ModRtWatchChanged *changed, ModRtWatchShape *shape);
/* A folder whose files the start serves (its romfs, patches; content_module: a content module's, any file of it) */
void modrt_watch_content(const char *root, int content_module);
/* The co-op room's hold (spec 7.6, "not hot"): while any hold is on nothing that changes in the mods folder is applied;
   what came waits, and applies when the last hold lets go. modrt_hot_held: 1 while one is on */
void modrt_hot_hold(int on);
int modrt_hot_held(void);
/* The watch's numbers (host/mod_watch.h ModWatchStats; zero before the start) and how many folders it places notices in */
struct ModWatchStats;
void modrt_watch_stats(struct ModWatchStats *out, int *folders);

/* (longshot) The loader's side of what host/mods.c's rescan found, on the main thread:
   modrt_added: a manifest mod found while the game runs (after its modrt_found, modrt_listed and modrt_files): 2 it
   starts (a script mod whose switch takes effect at once, on: at the next frame, the prompt asking for what it lacks), 1
   it loads now as files only (no script, content module or texture pack: host/mods.c rebuilds the layers with it), 0 it
   waits for the next start (off, or what a start makes), -1 it cannot load (its row says why).
   modrt_gone: a manifest mod's folder or package removed: its script stopped ("its files were removed"), its row off.
   modrt_package_changed: a package changed in place: 1 when it is a script mod whose switch takes effect at once and its
   mod.json is the same, unpacked again and reloaded at the next frame; 0 it takes a restart */
int modrt_added(const char *id);
void modrt_gone(const char *id);
/* At the end of host/mods.c's start: the loader's tables keep room for the mods found later (64), and never move again */
void modrt_reserve(void);
/* (host/hos_main.c, once the sandbox started) confined(): 1 when the process is confined, or the sandbox was turned off by
   choice. A script mod that was not on at the start starts live only when one was, or confined() says 1; else its row
   says "restart the game to start it (it runs confined)" and modrt_needs_restart is 1 for it (host/mods.c counts it in
   the menu's restart question) */
void modrt_confined_hook(int (*confined)(void));
int modrt_needs_restart(const char *id);
/* (host/mods.c, a game that started with no mod and found its first ones) the modcache folder, as modrt_resolve takes it */
void modrt_cache_root(const char *cache_dir);
int modrt_package_changed(const char *id);

/* A mod's content by its id, "owner/name:id" (":id" for the caller's own), as its game name: 1 with it in out, 0 when no
   mod that loads declared it (items.grant, items.held and actors.list take either) */
int modrt_content_resolve(const char *caller, const char *ref, size_t len, char *out, size_t cap);

/* After host/mods.c's start: the runtimes of the mods that start are made at the next acquire phase. Nothing when none
   starts */
void modrt_start(void);

/* ---- (longshot) the game's test mode (host/modapi/testing.c, docs/modding/testing.md): `--mod-tests <folder>` or
   HOS_MOD_TESTS runs the mods' own tests in the game, writes the results and quits ---- */

/* The game's part of the runner's setup API: the debug teleport's destinations and requests and the age switch
   (host/hos_main.c's, as the control bridge takes them), and the exit with a code. Any may be NULL */
typedef struct ModRtTestHooks {
    int (*destination)(int index, const char **child, const char **adult);
    int (*teleport)(int index);
    int (*age)(int adult);
    int (*result)(int ticket, char *why, size_t why_cap, char *map, size_t map_cap, int *accepted);
    void (*quit)(int code);   /* (need not return) */
} ModRtTestHooks;
/* 1 when the run is a test run (HOS_MOD_TESTS set; read once) */
int modrt_tests_on(void);
/* host/hos_main.c, before the options file, the sandbox and the mods are looked at (game_dir: the game's folder, no
   separator after it): --mod-tests <folder> or HOS_MOD_TESTS made whole, and HOS_MODS, HOS_MOD_TESTS_ONLY, HOS_MODS_DEV
   and HOS_MODS_LIST set from it (a list of the run's own in modcache/mod-tests/, made empty), the results' folder
   logs/mod-tests/ made and emptied, and the game's part kept. Nothing when neither is given */
void modrt_tests_args(int argc, char **argv, const char *game_dir, const ModRtTestHooks *hooks);
/* host/mods.c, walking the mods folder: whether a folder directly in it is one the run tests (always 1 outside a test run,
   and for a suite) */
int modrt_tests_wants(const char *name);
/* (tests/modrt_test.c) where the results go (UTF-8, made already) and the game's part, as modrt_tests_args sets them */
void modrt_tests_setup(const char *out_dir, const ModRtTestHooks *hooks);

/* The Mods tab's two lines for one of the loader's rows: what it is, and what keeps it off or what it is doing */
void modrt_tab(const char *id, char *detail, size_t detail_cap, char *note, size_t note_cap);

/* ---- the Mods tab's page of a script mod, the permission prompt and the dev overlay (MkwVkHost version 36, through
   host/mods.c and host/rx_backend.c; gpu/vk/modpage.h). The menu's thread; every string valid until the next call ---- */

/* The page of the mod with this id: 1, or 0 when it is no mod with a manifest (host/modapi/loader.c) */
int modrt_page(const char *id, MkwVkModPage *out);
/* Its declared setting k, with its value now: 1, or 0 past the end (host/modapi/settings.c) */
int modrt_setting(const char *id, int k, MkwVkModSetting *out);
/* The player's new value of setting k, as JSON text (null: its default): 1 when kept, 0 when it is not one of its values or
   cannot be changed now. The mod's settings.changed fires at the next frame (by "player") */
int modrt_setting_set(const char *id, int k, const char *json);
/* Its permission k (its permissions, then its optional permissions): 1, or 0 past the end (host/modapi/perms.c) */
int modrt_permission(const char *id, int k, MkwVkModPermission *out);
/* An optional permission switched by the player: kept in mods.json at once, applied at the next frame (permissions.changed) */
void modrt_permission_set(const char *id, int k, int on);

/* host/mods.c, before it turns a script mod on in the Mods tab: 1 when the game now asks for the permissions it lacks (the
   switch then waits for the answer: on a yes, the enable function given to modrt_grants_hook turns it on); 0 when nothing
   needs asking */
int modrt_prompt_on(const char *id);
/* The prompt waiting for an answer: 1 with it, 0 none (host/modapi/perms.c) */
int modrt_prompt(MkwVkModPrompt *out);
/* The player's answer to the prompt shown: 1 allow, 0 deny */
void modrt_prompt_answer(uint32_t serial, int allow);
/* host/mods.c's part of a grant: save writes a mod's "granted" list (JSON text, every permission it holds) into mods.json
   at once; enable turns a mod on (a yes to its ENABLE prompt). Called on the menu's thread */
void modrt_grants_hook(void (*save)(const char *id, const char *granted_json), void (*enable)(const char *id));

/* ---- (longshot, MkwVkHost version 36) the Mods tab's switch of a script mod while the game runs (spec 7.6; loader.c,
   "switched while the game runs") ---- */

/* host/mods.c, after modrt_listed: this manifest mod has files the start serves (a romfs or patches folder), so its switch
   takes effect at the next start */
void modrt_files(const char *id);
/* 1 when the mod's switch takes effect at once: a script mod with nothing a start makes (no files host/mods.c serves, no
   texture pack, not needed by a mod that has them); decided once, at modrt_resolve. 0: at the next start. Any thread */
int modrt_live(const char *id);
/* The Mods tab switched a live mod (host/mods.c, after mods.json has it): applied at the next frame. Off: lifecycle.stopping,
   then stopped, the mods that need it first; on: started as at the start, when the resolver loads it beside the mods that
   run. Nothing for a mod that is not live. The menu's thread */
void modrt_switch(const char *id, int on);
/* The running mods that need this one (a required dependency, through others too), which turning it off stops too: how
   many, their names in out (", " between). The menu's thread (its confirmation line) */
int modrt_dependents(const char *id, char *out, size_t cap);
/* A mod stopped by its faults, or whose entry failed, started again (its page's Start again): 1 when asked, at the next
   frame. The menu's thread */
int modrt_restart(const char *id);

/* (longshot) longshot/mods' switch of another mod (setEnabled: a system mod with mods.control, host/modapi/inspect.c), as
   the Mods tab's switch would turn it: host/mods.c's, kept in mods.json. set returns 1 when it was switched (or asks for
   its permissions first, as the tab does), 0 when it cannot be (no such mod, a required system mod off). The main thread */
void modrt_control_hook(int (*set)(const char *id, int on));

/* (longshot) The Discord status (docs/modding/system-mods.md#the-discord-status). longshot/presence's host
   (host/modapi/presence.c) is the transport's, host/discord_rpc.c: set keeps the activity the mod chose (copied whole)
   and returns 1 when a Discord client is connected now; clear keeps none; options gives the player's lines of
   longshot_options.ini and when the game started. Any thread; set once, before any mod runs. */
struct DiscordActivity_;
struct DiscordLines_;
typedef struct ModRtPresence {
    int (*set)(const struct DiscordActivity_ *a);
    void (*clear)(void);
    void (*options)(struct DiscordLines_ *out, long long *started);
} ModRtPresence;
void modrt_presence_hook(const ModRtPresence *p);
/* Every system mod of "enabled": "with-presence" (system/discord) started (at the next frame, as a live switch in the Mods
   tab starts one) or stopped: the transport's thread, when a Discord client answers with the row on, and when either
   goes. Kept when it comes before the start has listed the mods, and applied once it has. Any thread */
void modrt_presence_switch(int on);
/* 1 when the id is a system mod of "enabled": "with-presence" (host/modapi/system.c's table: MODRT_SYSTEM_PRESENCE). Its
   switch is the transport's, never the Mods tab's (host/mods.c) */
int modrt_system_presence(const char *id);

/* The dev overlay's running mod k (load order): 1, 0 past the end, -1 when dev mode is off (host/modapi/dev.c). k -1: 1
   while the built-in mod inspector runs on F8 (the overlay gives plain F8 up, keeps Shift+F8), 0 not; out unused */
int modrt_dev(int k, MkwVkModDev *out);
/* A reload of running mod k asked for (the overlay's key): done at the next frame */
void modrt_reload(int k);

#ifdef __cplusplus
}
#endif
