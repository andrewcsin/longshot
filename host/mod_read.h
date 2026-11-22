/* (longshot) Facts read from the game's data for longshot/content's read (Modding API spec 9.3, content.read): a row of one
   of the game's tables by its key, and a text of a message file by its label, as plain values (host/mod_read.c). Longshot's
   own, over bytes that may come from a mod (a table or a text archive it serves whole), so nothing in them is trusted:
   every offset is checked against the bytes, containers nest at most MOD_READ_DEPTH deep and a value's JSON is at most
   MOD_READ_JSON bytes. host/modapi/content_read.c reads the files on its thread and keeps them; tests/test_mod_content.py
   checks this over made-up files.

   A table (RSDB/<table>.Product.<n>.rstbl.byml.zs, decompressed): a BYML document (host/byml.h has the format) whose root is
   an array of dictionaries, each with its key in "__RowId" (a string). The rows are indexed once, sorted by key in byte
   order (the game's own are sorted so; a mod's file need not be), so a lookup is a binary search; the row found is made
   JSON from the bytes as they are, with no tree.

   A row as JSON: a dictionary an object (its keys as the document has them), an array an array, a string, a bool and a
   null as they are, an int, a uint and a float as numbers (a float to 9 digits, a double to 17; NaN and the infinities
   null), a 64-bit int or uint as a number while it is within 2^53 and as its decimal text past it, a hash map an object
   keyed by the hash's decimal text, and a binary null. A string that is not UTF-8 has U+FFFD for each byte that is not.

   A text (Mals/<code>.Product.<n>.sarc.zs, decompressed: a SARC of message files, host/mod_text.h): the label's text as
   plain UTF-8, the game's control tags left out (UTF-8 files: 0x0E, u16 group, u16 type, u16 size and that many bytes of
   parameters; 0x0F, u16 group, u16 type, a tag's end; UTF-16 files the same in 16-bit units, the parameters in bytes),
   up to its terminator. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_READ_DEPTH = 64, MOD_READ_JSON = 256 * 1024, MOD_READ_ROWS = 1 << 20, MOD_READ_PLACEMENTS_JSON = 8 << 20 };

typedef struct ModReadTable ModReadTable;
/* A table over data[0..n) (kept by the table, freed with it: it takes it over even when it fails), or NULL with *why */
ModReadTable *mod_read_table(uint8_t *data, size_t n, const char **why);
/* The row of key as JSON (malloc'd, *len its length): 1; 0 none; -1 with *why (too large, nested too deep, out of memory) */
int mod_read_table_row(const ModReadTable *t, const char *key, size_t klen, char **json, size_t *len, const char **why);
int mod_read_table_rows(const ModReadTable *t);
size_t mod_read_table_bytes(const ModReadTable *t);   /* (what it holds: its document and index) */
void mod_read_table_free(ModReadTable *t);
/* A whole BYML document whose root is a dictionary or an array (a component file), as JSON by the rules above: 1, or -1 with
   *why */
int mod_read_doc_json(const uint8_t *data, size_t n, char **json, size_t *len, const char **why);
/* A map's placements file (Banc/.../<map>_Dynamic.bcett.byml, decompressed: a dictionary whose "Actors" is an array of
   dictionaries, each with "Gyaml" its actor, "Hash" its 64-bit placement id, "Translate" its position and "Dynamic" its
   parameters) as the members of a JSON array, appended to *json (malloc'd and grown, *len its length, *count the members
   so far: each after the first comma-separated), each {"id": 16 lower-case hex digits, "actor", "layer": layer,
   "position": [x, y, z], "params": the Dynamic by the rules above, {} without one}. An actor without a Gyaml or a Hash,
   with a Hash of 0, or with a Translate that is not three finite numbers (an int, a uint, a float or a double each) is
   left out; one without a Translate is at [0, 0, 0]. param non-NULL keeps only those whose Dynamic has that key, actor
   non-NULL only that actor's. With file non-NULL each has "file": file too (the map's file in the RomFS, which
   content.change names); one with a Name string has "name" (a Gossip Stone's is its message's label). The whole is at most
   MOD_READ_PLACEMENTS_JSON bytes. 1, or -1 with *why (no BYML, no Actors, broken, too large) */
int mod_read_placements_json(const uint8_t *data, size_t n, const char *layer, const char *file, const char *param,
                             const char *actor, char **json, size_t *len, int *count, const char **why);
/* The same in parts (host/modapi/content_read.c delivers a map's placements so): from the Actors' entry *next on, members
   appended until *json holds part bytes or more, one placement at most MOD_READ_JSON bytes. *next is then the entry to go
   on from: 2 when there are more, 1 when the file is done, -1 with *why. part 0: no parts (mod_read_placements_json) */
int mod_read_placements_part(const uint8_t *data, size_t n, const char *layer, const char *file, const char *param,
                             const char *actor, uint32_t *next, size_t part, char **json, size_t *len, int *count,
                             const char **why);

typedef struct ModReadTexts ModReadTexts;
/* A text archive over sarc[0..n) (taken over, as mod_read_table's), or NULL with *why (not a SARC archive) */
ModReadTexts *mod_read_texts(uint8_t *sarc, size_t n, const char **why);
/* The text of label in message file `file` as plain UTF-8 (malloc'd, ended): 1; 0 when the archive has no such file or the
   file no such label; -1 with *why (the file is no message file, out of memory). The message files read are kept */
int mod_read_text(ModReadTexts *t, const char *file, const char *label, char **out, size_t *len, const char **why);
size_t mod_read_texts_bytes(const ModReadTexts *t);
void mod_read_texts_free(ModReadTexts *t);

/* s[0..n) as a JSON string (malloc'd, ended; *len its length), bytes that are not UTF-8 as U+FFFD; NULL out of memory */
char *mod_read_json_string(const char *s, size_t n, size_t *len);

/* A message text's bytes (in encoding 0 UTF-8, 1 UTF-16 little-endian) as plain UTF-8 into out (at least 3 * len + 1
   bytes), its control tags left out, up to its terminator: the length written (out ended) */
size_t mod_read_plain(const uint8_t *text, size_t len, int encoding, char *out);

/* The text archive's code (USen, EUfr...) of a language: an archive's code as it is, or a language tag ("en", "en-GB",
   "fr-CA", "es-419", "pt-BR", "zh-Hans"... as host/nn_applet.c names the game's languages; case not minded); NULL none */
const char *mod_read_archive_code(const char *language, size_t len);
/* 1 when s[0..n) is a table's name (letters and digits, 1 to 64), for kind 0; a message file's path inside its archive (kind
   1: letters, digits, _ - . and /, 1 to 200, no part empty, "." or "..") */
int mod_read_name_ok(const char *s, size_t n, int kind);

#ifdef __cplusplus
}
#endif
