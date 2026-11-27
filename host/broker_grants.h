/* (longshot) What a mod may be granted of mods' network, as its own files say: read by the broker itself (host/broker_net.c's
   engine, when it runs in the broker), never taken from the confined game (docs/dev/reference/broker-net.md#grants).

   The game names a mod's grant by the mod's id (BNET_M_GRANT). The broker reads that id's manifest (mod.toml or mod.json) from the profile's
   mods/, the development mods' folders (LONGSHOT_DEV_MODS) and the game folder's system_mods/, which the confined game can
   read but never
   write (Landlock; the AppContainer's permissions), each time the game sends a grant: a mod added or changed while the game
   runs (hot reload) is read as it is then. What the manifest requires (its permissions, and its "net" origins that
   optionalPermissions does not list) is the most a grant may hold: net:* (any), net.lan (lan), its net:<origin>s, and, for
   a system mod (system/<name>) that requires the permission ipc, its "ipc" patterns. The player's yes is the profile's profile.json's, which
   the game writes, so the broker cannot tell a grant the player gave from one the game made up; what it holds is that no
   grant is wider than what the player was asked about when the mod was switched on, and that a made-up id is granted
   nothing. An optional permission is outside the bound (audit N6): the player is asked it only when the mod asks, so a
   game taken over could claim a yes to one no player ever saw.

   The copies of an id that count are the ones the loader can load (game/crates/api/src/loader): a folder with a manifest
   at mods/<name>/, or in an owner's folder at <owner>/<name> of its id; a package (.lsmod, or .zip with a manifest at its root)
   anywhere; folders and packages whose names start with '.', '-' or '_' are skipped, at most 4 deep, as the loader finds
   them. Several copies of one id: what any of them declares (the loader loads one of them, or none). Plain C, no state but
   the roots; safe from any thread once the roots are set. */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int copies;            /* manifests of the id that were read and parsed */
    int any, lan;          /* net:* and net.lan declared */
    char **origins;        /* its net:<origin>s' origins, normalized (bnet_origin_of) */
    int n;
    char **ipc;            /* a system mod's "ipc" patterns, with the permission ipc declared */
    int nipc;
} BgrBound;

/* (the broker, before the game is confined: host/broker.c, host/broker_windows.c) where it reads manifests: mods (the
   profile's mods/: <LONGSHOT_PROFILE>/mods) and system (<game>/system_mods); NULL leaves one unread. Copied. UTF-8 paths */
void bgr_roots(const char *mods, const char *system);
/* The development mods' folders (LONGSHOT_DEV_MODS: joined by the system's path separator, each a mod's folder), whose
   manifests are read too; NULL or "" none. Copied */
void bgr_dev_mods(const char *list);
/* The same as the game finds them (game/crates/api/src/loader): the profile's mods/ (none without LONGSHOT_PROFILE),
   LONGSHOT_DEV_MODS's folders, <game_dir>/system_mods. Read from this process's environment, which the game's was before
   it confined itself */
void bgr_roots_of_game(const char *game_dir);
/* Whether bgr_roots was given a root: a broker that was given none grants nothing */
int bgr_have_roots(void);
/* What id's manifests declare, read now: 1 with *b filled (free it with bgr_bound_free), 0 when no copy of id was read (b
   empty: nothing may be granted) */
int bgr_bound_of(const char *id, BgrBound *b);
void bgr_bound_free(BgrBound *b);
/* Whether a grant (as BNET_M_GRANT holds it: origins normalized, ipc patterns as the manifest writes them) is within b: 1,
   or 0 with why ("net.lan is not among its manifest's required permissions") */
int bgr_within(const BgrBound *b, int any, int lan, const char *const *origins, int n, const char *const *ipc, int nipc,
               char *why, size_t cap);

#ifdef __cplusplus
}
#endif
