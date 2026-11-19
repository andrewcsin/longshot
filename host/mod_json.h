/* A strict JSON reader for the files mods bring (mod.json; host/mod_json.c), as a tree of values.

   Main has no JSON reader to share: host/control.c's is private to the control bridge, takes lone surrogates and does not
   check UTF-8, and the one of mods.json (host/mods_list.c, on #134) is private to that file and reads only its shape. This
   one reads any JSON text strictly, so that every reader of a manifest (the launcher's too) takes the same thing from it.
   Its grammar and UTF-8 rules are mods_list.c's; its duplicate keys are not: mods_list.c keeps a key twice and lets the
   later one count, as its file is written by programs, while a manifest is written by hand and a key twice is refused:

     - RFC 8259: one value, objects, arrays, strings, numbers, true, false, null; nothing after it but white space;
     - UTF-8 throughout, a byte order mark before the value allowed; escapes decoded, surrogate pairs joined, a lone
       surrogate and \u0000 refused (strings are C strings);
     - a key twice in one object refused (parsers disagree on which one counts), found by sorting the keys;
     - at most MOD_JSON_DEPTH arrays and objects inside each other, MOD_JSON_MEMBERS values in one (or the caller's cap:
       mod_json_parse_members), and MOD_JSON_MAX bytes.

   Plain C, no globals: the launcher could call it too. */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_JSON_DEPTH = 64, MOD_JSON_MEMBERS = 4096, MOD_JSON_MAX = 1 << 20 };

typedef enum { MOD_JSON_NULL, MOD_JSON_FALSE, MOD_JSON_TRUE, MOD_JSON_NUMBER, MOD_JSON_STRING, MOD_JSON_ARRAY, MOD_JSON_OBJECT } ModJsonType;

typedef struct ModJson {
    ModJsonType type;
    char *key;               /* in an object: its key (decoded); else NULL */
    char *str;               /* a string's text (decoded, NUL-terminated) */
    double num;              /* a number's value */
    struct ModJson *child;   /* an array's or an object's first value */
    struct ModJson *next;    /* the next value in its array or object */
    int count;               /* an array's or an object's values */
    size_t start, end;       /* where the value is in the text: [start, end) */
} ModJson;

/* The text's value: the root, or NULL with why */
ModJson *mod_json_parse(const char *text, size_t len, char *why, size_t why_cap);
/* The same with another cap of values in one array or object than MOD_JSON_MEMBERS (a mods' UI batch: MODUI_OPS) */
ModJson *mod_json_parse_members(const char *text, size_t len, int members, char *why, size_t why_cap);
void mod_json_free(ModJson *v);
/* An object's value of key, or NULL */
const ModJson *mod_json_get(const ModJson *obj, const char *key);

#ifdef __cplusplus
}
#endif
