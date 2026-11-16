/* Co-op, story scenes: which of the game's flags only say "this scene was played", made on this PC from this PC's own game files.

   The game keeps a saved Bool for every event it plays, named by MurmurHash3 of "HavePlayedEvent." and the event's name (the name
   is the row id of the EventSetting table in the game's RSDB folder: a cutscene, a talk, a chest's opening...). Shared like every
   other saved flag, such a flag makes a player's game skip a scene another player watched, and the game's own change that goes
   with the scene (a ladder that falls) is not made there. With the room's rule "Story scenes: each player" those flags stay each
   player's own, and what a scene gives (items, opened doors and chests, defeated bosses: other flags) is shared as before.

   One kind of played flag is not each player's own: one that other data of the game names, in a flow, a map placement, an AI
   schedule, a logic graph or an actor pack (the string "HavePlayedEvent.<name>" is in a file of the folders scanned below). Something
   reads it, a door or a person appears or a way opens by it, so it stays shared whatever the rule. The list of the flags that are
   each player's own is the events of the table less those names. No name, hash or list of the game's flags is in the source: this
   module reads the player's RomFS through the callbacks of CoopSceneFiles and keeps the result in a cache file of the player's.

   The module reads no guest memory and takes no lock; the host side (host/oot_coop.c) makes the list on a thread of its own,
   because reading the thousands of files takes a few seconds, once per game copy (the cache). */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    COOP_SCENES_VERSION = 1,     /* the list's own version: part of its stamp and of its cache, so a changed rule is a new list */
    COOP_SCENES_NAME_MAX = 255   /* the longest event name taken: a longer one is never listed (it stays shared) */
};

/* The game's RomFS as the host reads it. Paths are relative with '/', no slash at the ends ("" the root). */
typedef struct CoopSceneFiles {
    void *user;
    /* each(ctx, name, is_dir, size) for every entry of a folder; 1 when the folder was read (an each that answers 0 stops the listing) */
    int (*list)(void *user, const char *rel, int (*each)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx);
    /* a file whole: 1 with *data malloc'd (the module frees it) and *size; 0 when it is missing, unreadable or past the host's bound */
    int (*read)(void *user, const char *rel, uint8_t **data, size_t *size);
    /* what a ".zs" file's bytes decode to (zstd, with the game's dictionaries): 1 with *out malloc'd; 0 when they cannot be decoded */
    int (*unzs)(void *user, const char *rel, const uint8_t *in, size_t n, uint8_t **out, size_t *out_n);
} CoopSceneFiles;

typedef struct CoopScenes {
    uint32_t *hash;     /* sorted, no repeat: the played flags that stay each player's own */
    size_t n;
    uint32_t events;    /* the events of the game's table (flags "played"), each name once */
    uint32_t gated;     /* of them the flags other data of the game names: shared whatever the rule */
    uint32_t files;     /* files read and searched */
    uint32_t skipped;   /* files that could not be read or decoded (counted, never guessed from) */
    uint32_t stamp;     /* of the list (0: empty): what the progress schema holds, so that two games with other lists do not merge */
} CoopScenes;

uint32_t coop_scene_hash(const char *name);                    /* MurmurHash3 x86 32, seed 0: the game's own flag hash */
uint32_t coop_scenes_stamp(const uint32_t *hash, size_t n);    /* of a sorted list; 0 for none */

/* Makes the list from the files. out must be zeroed, or a list made before (it is freed). 1 when made (out->n may be 0 only when
   every event is named by other data); 0 with a sentence in why (when cap is not 0) and out empty: the files cannot be listed, the
   EventSetting table cannot be read or decoded or names no event, or the tree is larger than any game's. */
int coop_scenes_make(const CoopSceneFiles *files, CoopScenes *out, char *why, size_t cap);

/* What a cached list was made from: the names and sizes of the files the scan reads. 0 when the tree cannot be listed. */
uint32_t coop_scenes_key(const CoopSceneFiles *files);

/* The cache file: out malloc'd (free it), 1; 0 for an empty list. unpack: 1 and the list when b is exactly such a file made for key
   (its sum, count, order and version all hold), else 0 and out empty. */
int coop_scenes_pack(const CoopScenes *s, uint32_t key, uint8_t **out, size_t *n);
int coop_scenes_unpack(const uint8_t *b, size_t n, uint32_t key, CoopScenes *out);

void coop_scenes_free(CoopScenes *s);

static inline int coop_scenes_has(const CoopScenes *s, uint32_t hash) {
    if (!s || !hash || !s->hash) return 0;
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (s->hash[mid] == hash) return 1;
        if (s->hash[mid] < hash) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}
