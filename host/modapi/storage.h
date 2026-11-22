/* The script mods' storage (host/modapi/storage.c: the `storage` namespace, Modding API spec 9.5 and 9.6), as the rest of the
   host sees it. Plain C with no interpreter in it, so host/nn_fs.c and host/hos_main.c can include it.

   The file system and the save request tell it about the game's save slots, from whatever thread the game used; it acts on
   them at the next acquire phase, on the game's main thread (modstore_frame):

     MODSTORE_REQUEST      the game asked for a save (host/hos_main.c hos_oot_trace_save, the save.request site, when the
                           request is not suppressed): each mod's storage.save data is taken as it is now
     MODSTORE_READ         the game opened a slot's progress.sav to read it (host/nn_fs.c OpenFile): it loads that slot, so
                           storage.save holds that slot's committed data, and uncommitted changes are dropped
     MODSTORE_WRITTEN      the game's save of a slot's progress.sav is done (host/nn_fs.c: CloseFile of a file it wrote
                           with every write and resize whole, or a RenameFile onto it; in a staged save, told at the Commit
                           that publishes it, never for one a remount discards): the data taken at the request is
                           committed to that slot, on the disk
     MODSTORE_CREATED      the game made a slot's folder or progress.sav anew (CreateDirectory, CreateFile): a new
                           playthrough in that slot, whose data starts empty
     MODSTORE_DELETED      the game deleted a slot's folder or progress.sav: the slot's mod data goes too
     MODSTORE_STAGED       in a staged save, the game's save of a slot's progress.sav is closed whole (host/nn_fs.c, as for
                           MODSTORE_WRITTEN), its Commit still to come: the data taken at the request (or the data now) is
                           kept for that slot, and the Commit's MODSTORE_WRITTEN commits it, a MODSTORE_READ between the two
                           (the game loading this slot or another) losing nothing
     MODSTORE_UNSTAGED     that staged save is no save any more (a later write of the file failed, or the work copy was
                           thrown away at a remount): what was kept for the slot is dropped

   With no script mod started, none of this is reached past one relaxed load (modstore_watching), and nothing is written. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MODSTORE_REQUEST, MODSTORE_READ, MODSTORE_WRITTEN, MODSTORE_CREATED, MODSTORE_DELETED, MODSTORE_STAGED,
       MODSTORE_UNSTAGED };

/* Whether any mod's storage is open (a script mod started): the file system's notes are wanted. One relaxed load */
int modstore_watching(void);

/* What the game did to slot (from 0; -1 for MODSTORE_REQUEST, which names no slot). Any thread; cheap: queued for
   modstore_frame */
void modstore_note(int what, int slot);

/* The slot a save path names, or -1: rel is a path inside the save folder (the game's "slot_00/progress.sav"; '/' or '\'),
   file 1 for the slot's progress.sav, 0 for the slot's folder itself */
int modstore_slot_of(const char *rel, int file);

/* A mod that starts: its storage is opened (its global and profile data read now, before its entry module runs, and its
   storage.save data when a slot is loaded). The loader calls it on the main thread, with the manifest's id and version */
void modstore_attach(const char *id, uint32_t major, uint32_t minor, uint32_t patch);

/* At the acquire phase, on the main thread, before the mods' frame event: the notes acted on, and the global and profile
   data that changed handed to the writer */
void modstore_frame(void);

/* storage.save.loaded fired, when the working data became a slot's (or none) since the last time: after the frame event
   and before update, at the acquire phase, on the main thread (the loader calls it; nothing when no script mod started) */
void modstore_fire_loaded(void);

/* Every change kept so far handed to the writer (the notes not yet acted on are acted on first), then up to timeout_ns
   waiting for it to be on the disk. Any thread: the game's close calls it (host/nn_fs.c hos_fs_wait_writes) */
void modstore_flush(int64_t timeout_ns);

/* The storage namespace's features: all of them, always (the service is the host's own). f is an lsapi_feature */
int modstore_has(int feature);

/* ---- the values of a mod's declared settings (host/modapi/settings.c): a store of their own, "<id>+settings" beside the
   mod's data (<owner>~<name>+settings.json in each scope's folder), whatever the mod's permissions. Any thread ---- */

/* A mod that starts with declared settings: their store opened (its global and profile values read now) */
void modstore_settings_attach(const char *mod, uint32_t major, uint32_t minor, uint32_t patch);
/* A setting's stored value: 1 with its JSON text in *json (malloc'd), 0 when none is stored, -1 when the scope's file is
   refused (a newer version's: NewerDataError). scope: 0 global, 1 profile, 2 save */
int modstore_setting_get(const char *mod, int scope, const char *key, char **json);
/* A setting's value kept (json NULL: taken out, its default again): 1, 0 when it could not be kept (out of memory, the
   scope full), -1 when the scope's file is refused. now: handed to the writer at once (the Mods tab's) */
int modstore_setting_put(const char *mod, int scope, const char *key, const char *json, int now);
/* A number that changes each time storage.save's working data becomes a slot's (or none): settings.c's save scope */
unsigned modstore_save_serial(void);
/* 1 while a playthrough's data is open (a slot loaded or saved, or play begun since the title screen) */
int modstore_save_open(void);

/* ---- (longshot) a mod's own data from C (host/modapi/native.c: a native mod's storage_get and storage_set, LSN 1.1): the
   store its script has (<owner>~<name>.json in each scope's folder), with the script's rules (key bytes, quotas, key
   count). A native mod's start attaches it (modstore_attach) when its manifest asks for storage. Any thread ---- */

/* The key's value: 1 with its JSON text in *json (malloc'd), 0 when it has none (or the arguments are not a scope and a key of
   1 to 256 bytes), -1 when the scope's file is refused (a newer version's) */
int modstore_mod_get(const char *mod, int scope, const char *key, char **json);
/* The key's value kept (json, checked JSON text; NULL takes the key out): 1, 0 when it is not (past the scope's quota or key
   count, logged; out of memory; the arguments), -1 when the scope's file is refused */
int modstore_mod_put(const char *mod, int scope, const char *key, const char *json);

#ifdef __cplusplus
}
#endif
