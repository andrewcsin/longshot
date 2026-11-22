/* (longshot) mods-trust.json: what the player said yes to that would let a mod's code run as the player, kept where the
   confined game cannot write it (docs/dev/reference/mods.md#the-trust-file).

     { "mods": [ { "id": "<the mod's id, as mods.json names it>", "accepted": "sha256:<64 hex>",
                   "granted": ["native", "memory.write"] }, ... ] }

   "accepted" is the hash of the mod's code the player accepted (host/mods.c code_hash), and "granted" the permissions of
   the unsafe tier the player granted it (MODS_TRUST_UNSAFE). mods.json, which the confined game writes in place, keeps the
   order, the switches and the other grants; an "accepted" or an unsafe "granted" there counts for nothing. A game the
   sandbox confines reads this file and never writes it (Landlock and the AppContainer give it read alone). Since it may
   have been taken over, the broker keeps for it only what narrows the file (BROKER_TRUST, host/broker_frame.h): a grant
   taken back. Code accepted and an unsafe grant come from the launcher, which writes "accepted", or from a game that is
   not confined (no script mod on), which writes the file itself: a confined game's yes to those lasts its run. The build (nx2/exefs_patches.py, native_mods.py, mod_sites.py)
   reads acceptance from it alone.

   Its place: beside the list, named after it (mods.json's is mods-trust.json, HOS_MODS_LIST's x.json x-trust.json), but
   for a list in the game folder's user/ folder, which the sandbox lets the game write: then the game folder's own
   mods-trust.json, which it does not. A list the launcher names (HOS_MODS_LIST) must be in a folder the game does not write.
   Its shape is mods.json's (host/mods_list.h, read by mods_list_parse) without the switches: an entry's "enabled" and the
   file's "cheats" mean nothing here and are not written. Written in place (never a new file moved over it), so the sandbox's
   read rule, made on the file at the start, holds for the whole run. Plain C over host/mods_list.c and host/mod_json.c. */
#pragma once
#include <stddef.h>

#define MODS_TRUST_SUFFIX "-trust.json"
/* the permissions whose grant the trust file keeps: the unsafe tier's a player's mod may hold (modapi/schema/api.toml risk
   "unsafe", not system-only), NULL-ended */
extern const char *const mods_trust_unsafe_names[];

/* The trust file of the list at list_path: its name without ".json" (when it has it), then "-trust.json", beside it; in
   game_dir (the game folder, with or without its separator; NULL none) when the list is in game_dir's user/ folder. 1, or 0
   when it does not fit */
int mods_trust_path(const char *list_path, const char *game_dir, char *out, size_t cap);
/* Whether a permission's grant is the trust file's (one of mods_trust_unsafe_names) */
int mods_trust_unsafe(const char *permission);
/* A mod's id the file may name: UTF-8 text of 1 to 600 bytes, no control character */
int mods_trust_id_ok(const char *id);
/* Whether value is one key takes: "accepted" "sha256:" and 64 lower-case hex digits; "granted" a JSON array of names of
   mods_trust_unsafe_names, each at most once ("[]" none) */
int mods_trust_value_ok(const char *key, const char *value);
/* The file's text (len bytes; NULL or 0 bytes: none yet) with id's key set to value ("accepted": the hash, written as a JSON
   string; "granted": the JSON array as it is), as the new text (malloc'd, *out_len its bytes); NULL with *why when the text
   is not a list or the value is not one the key takes */
char *mods_trust_edit(const char *text, size_t len, const char *id, const char *key, const char *value, size_t *out_len,
                      const char **why);
/* Two "granted" arrays as one (JSON text each, NULL none): listed's names that are not the trust file's (mods.json's), then
   trusted's that are, each once, as a JSON array (malloc'd). A name that is not a permission's (a quote, a backslash, a
   control character) is left out. NULL when both are NULL or out of memory */
char *mods_trust_granted(const char *listed, const char *trusted);
/* text written to path in place (an existing file overwritten and cut to len, else made): 1 written whole */
int mods_trust_write_file(const char *path, const char *text, size_t len);

/* ---- the broker's request (BROKER_TRUST, host/broker_frame.h): "<id>\0<key>\0<value>\0" ---- */
#define MODS_TRUST_RECORDS_MAX 256   /* records the broker keeps a run, at most */
/* The request's payload for id, key and value into out: its bytes, 0 when it does not fit */
size_t mods_trust_request(char *out, size_t cap, const char *id, const char *key, const char *value);
/* (the broker) a request's payload kept in the trust file at path, which the broker read the place of before the game was
   confined: 0 kept; 1 refused (not three strings, not an id, a key or a value the file takes, or one that is not a narrowing
   of what the file holds: "accepted" another hash than its own, a "granted" with a name it does not grant: why says which);
   2 the file could not be read or written. The broker shows nothing: it keeps no yes, only a grant taken back */
int mods_trust_record(const char *path, const void *payload, size_t n, char *why, size_t cap);
