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
   (docs/parity-gates.md, gate 5). */
#pragma once
#include <stddef.h>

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

/* 1 when the mod.json modrt_found read for this id cannot be read (the id is then "local/<rel>"; host/mods.c serves its
   romfs folder as an emulator mod's). 0 for a folder that is not where its id goes: it is refused whole, romfs too */
int modrt_broken(const char *id);

/* Each row modrt_found gave, in the Mods tab's order (mods.json's, then the mods it does not name): whether it is on, and its
   entry's "version" (the pinned version) and "granted" values as mods.json has them (JSON text; NULL when the entry has
   none) */
void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json);

/* Decides what loads and what starts (steps 1 to 3 above) and logs each mod's outcome. cache_dir: the game's modcache folder
   (UTF-8), made only when a package is unpacked */
void modrt_resolve(const char *cache_dir);

/* 1 when the resolver loads this mod (with a script or without one: its files are served as an emulator mod's are) */
int modrt_loads(const char *id);

/* After host/mods.c's start: the runtimes of the mods that start are made at the next acquire phase. Nothing when none
   starts */
void modrt_start(void);

/* The Mods tab's two lines for one of the loader's rows: what it is, and what keeps it off or what it is doing */
void modrt_tab(const char *id, char *detail, size_t detail_cap, char *note, size_t note_cap);

#ifdef __cplusplus
}
#endif
