/* (longshot) The pure pieces of the bridge's `actors` and `labels` (host/hos_main.c oot_actors_run and
   oot_labels_tick, host/control_radar.inc cmd_labels): the name-prefix filter, the placement hash as text, the label's text and
   the nearest-first order. No game in here: tests/oot_actor_labels_test.c runs them in a second (tests/test_oot_actor_labels.py).

   A placed actor's placement hash is the u64 at [actor +0x3d8] +0x88 (read in a game for this build: the hashes read from a ReDead,
   a Gold Skulltula and four Keese in the graveyard are the `Hash` of Graveyard_Child's placements with those Gyaml names in the
   game's own Banc files). An actor the game made at run time (Link, the camera, a bridge spawn) has all ones there; a pointer that
   is not readable gives none. Mod tools often write the hash in decimal (as the randomizer's check ids do,
   "chest:10905582354954996284"); C's %#llx is the hex the bridge always gave. */
#pragma once

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OOT_AL_PREFIXES 8   /* (at most this many prefixes in a filter) */
#define OOT_AL_PREFIX_LEN 32
typedef struct {
    int n;
    char p[OOT_AL_PREFIXES][OOT_AL_PREFIX_LEN];   /* (lower case) */
} OotAlPrefixes;

/* A list of name prefixes, separated by commas or spaces ("Enemy_,Obj_ Npc_"), into *out (lower case). 1 done (none at all is
   an empty filter: every name matches); 0 refused: more than OOT_AL_PREFIXES, one of OOT_AL_PREFIX_LEN or more characters, or a
   character that is not a letter, digit or underscore (*out is then left empty) */
static inline int oot_al_prefixes_parse(const char *text, OotAlPrefixes *out) {
    memset(out, 0, sizeof *out);
    for (const char *p = text ? text : ""; *p;) {
        while (*p == ',' || *p == ' ') p++;
        if (!*p) break;
        size_t n = 0;
        char word[OOT_AL_PREFIX_LEN];
        for (; *p && *p != ',' && *p != ' '; p++, n++) {
            const unsigned char ch = (unsigned char)*p;
            if (n + 1 >= sizeof word || !(isalnum(ch) || ch == '_')) return memset(out, 0, sizeof *out), 0;
            word[n] = (char)tolower(ch);
        }
        word[n] = 0;
        if (out->n == OOT_AL_PREFIXES) return memset(out, 0, sizeof *out), 0;
        memcpy(out->p[out->n++], word, n + 1);
    }
    return 1;
}
/* The filter as text, comma separated, for a reply ("enemy_,obj_"; "" none) */
static inline void oot_al_prefixes_text(const OotAlPrefixes *f, char *out, size_t cap) {
    size_t used = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < f->n && used + 1 < cap; i++) used += (size_t)snprintf(out + used, cap - used, "%s%s", i ? "," : "", f->p[i]);
}
/* 1 when name starts with one of the prefixes (case ignored), or the filter is empty */
static inline int oot_al_prefix_match(const OotAlPrefixes *f, const char *name) {
    if (!f->n) return 1;
    for (int i = 0; i < f->n; i++) {
        const char *q = f->p[i];
        size_t k = 0;
        while (q[k] && name[k] && tolower((unsigned char)name[k]) == q[k]) k++;
        if (!q[k]) return 1;
    }
    return 0;
}

/* Whether a read placement hash is a placement's: read (have), not all ones (made at run time) and not 0 */
static inline int oot_al_placed(int have, uint64_t hash) { return have && hash != ~0ULL && hash != 0; }
/* The placement hash as JSON values: hex ("0x..." as %#llx, null when not read) and hash_id (the decimal form, null when not a
   placement's), each with its quotes */
static inline void oot_al_hash_json(int have, uint64_t hash, char hex[24], char dec[24]) {
    if (have) snprintf(hex, 24, "\"%#llx\"", (unsigned long long)hash);
    else snprintf(hex, 24, "null");
    if (oot_al_placed(have, hash)) snprintf(dec, 24, "\"%llu\"", (unsigned long long)hash);
    else snprintf(dec, 24, "null");
}
/* How a placed actor's id is written in a label: hex (the bridge's original "0x..."), dec (the decimal hash id, up to 20 digits)
   or both ("0x<hex> <dec>") */
enum { OOT_AL_FMT_HEX, OOT_AL_FMT_DEC, OOT_AL_FMT_BOTH };
/* "hex", "dec" or "both" (case ignored) as a format; -1 when it is none of them */
static inline int oot_al_format_parse(const char *t) {
    char low[8];
    size_t n = 0;
    for (; t && t[n] && n < sizeof low - 1; n++) low[n] = (char)tolower((unsigned char)t[n]);
    if (!t || t[n]) return -1;
    low[n] = 0;
    return !strcmp(low, "hex") ? OOT_AL_FMT_HEX : !strcmp(low, "dec") ? OOT_AL_FMT_DEC : !strcmp(low, "both") ? OOT_AL_FMT_BOTH : -1;
}
static inline const char *oot_al_format_name(int f) { return f == OOT_AL_FMT_DEC ? "dec" : f == OOT_AL_FMT_BOTH ? "both" : "hex"; }
/* the id as text in a format: at most 18 + 1 + 20 characters and the end */
static inline void oot_al_id_text(uint64_t hash, int fmt, char out[48]) {
    if (fmt == OOT_AL_FMT_DEC) snprintf(out, 48, "%llu", (unsigned long long)hash);
    else if (fmt == OOT_AL_FMT_BOTH) snprintf(out, 48, "%#llx %llu", (unsigned long long)hash, (unsigned long long)hash);
    else snprintf(out, 48, "%#llx", (unsigned long long)hash);
}

/* ---- Label colours. A kind from the actor's name (the actor names of the remake's own placements: Obj_TBox_A_01,
   Obj_Pot_A_01..08, Obj_Plant_Grass_A_01, Enemy_Skulltula_Gold, Item_Token_Gold, Obj_Heart, Obj_Heart_Piece, Obj_Rupee_Green,
   Item_Bomb, Enemy_Stalfos, Npc_Navi, Obj_LiftRock_A_01, Land_Kokiri_DekuTree_A_04, Area...), and a colour per kind; the names
   table may also give a colour per hash (#rrggbb or a kind's name). A colour is 0x1000000 | 0xRRGGBB, 0: none (the renderer's
   own light blue). The palette is the phone panel's (playtest/panel actor-labels-colour.tsv), so the game and the phone agree. ---- */
enum { OOT_AL_K_CHEST, OOT_AL_K_POT, OOT_AL_K_GRASS, OOT_AL_K_GS, OOT_AL_K_HEART, OOT_AL_K_ITEM, OOT_AL_K_ENEMY, OOT_AL_K_NPC,
       OOT_AL_K_OBJECT, OOT_AL_K_SCENERY, OOT_AL_KINDS };
#define OOT_AL_COLOR_SET 0x1000000u
static inline const char *oot_al_kind_name(int k) {
    static const char *const n[OOT_AL_KINDS] = {"chest", "pot", "grass", "gs", "heart", "item", "enemy", "npc", "object", "scenery"};
    return k >= 0 && k < OOT_AL_KINDS ? n[k] : "object";
}
static inline unsigned oot_al_kind_color(int k) {
    static const unsigned c[OOT_AL_KINDS] = {0xf5c542, 0xc98a4b, 0x5cc46a, 0xe0463c, 0xff6fa8, 0x4fc3f7, 0xff8a3d, 0xb48cf2, 0xcfd8dc, 0x78909c};
    return OOT_AL_COLOR_SET | (k >= 0 && k < OOT_AL_KINDS ? c[k] : c[OOT_AL_K_OBJECT]);
}
/* case-insensitive: whether the '_'-separated word w (length n) of a name is `lit` (whole) or, with prefix, starts with it */
static inline int oot_al_word_is(const char *w, size_t n, const char *lit, int prefix) {
    const size_t l = strlen(lit);
    if (n < l || (!prefix && n != l)) return 0;
    for (size_t i = 0; i < l; i++) if (tolower((unsigned char)w[i]) != lit[i]) return 0;
    return 1;
}
/* The kind of an actor from its name (case ignored). Scenery first (Land_*, Area*: map pieces and trigger volumes, even
   Land_SkulltulaGold_SpiderWeb); then by words: gold skulltulas (a word `skulltula` followed by `gold`, `*goldst*`, Item_Token_Gold),
   chests (a word starting `tbox`), pots (`pot`, `tsubo`), grass (`grass`, `kusa*`, `bush`), hearts (`heart*`), rupees (`rupee*`)
   and Item_* are items; then Enemy_*, Npc_*; anything else (Obj_*, other) is an object. A rupee counter volume
   (Obj_silverRupeeCounter) is an object, not a rupee: only a word starting `rupee` counts */
static inline int oot_al_kind(const char *name) {
    if (!name) return OOT_AL_K_OBJECT;
    if (oot_al_word_is(name, strlen(name), "land_", 1) || oot_al_word_is(name, strlen(name), "area", 1)) return OOT_AL_K_SCENERY;
    int enemy = 0, npc = 0, item = 0, first = 1, prev_skull = 0;
    int gs = 0, chest = 0, pot = 0, grass = 0, heart = 0, rupee = 0;
    for (const char *p = name; *p;) {
        const char *e = p;
        while (*e && *e != '_') e++;
        const size_t n = (size_t)(e - p);
        if (first) enemy = oot_al_word_is(p, n, "enemy", 0), npc = oot_al_word_is(p, n, "npc", 0), item = oot_al_word_is(p, n, "item", 0);
        else {
            if (prev_skull && oot_al_word_is(p, n, "gold", 1)) gs = 1;
            if (item && oot_al_word_is(p, n, "token", 0) && e[0] == '_' && oot_al_word_is(e + 1, 4, "gold", 0)) gs = 1;
        }
        if (oot_al_word_is(p, n, "goldst", 1)) gs = 1;
        if (oot_al_word_is(p, n, "tbox", 1)) chest = 1;
        if (oot_al_word_is(p, n, "pot", 0) || oot_al_word_is(p, n, "tsubo", 1)) pot = 1;
        if (oot_al_word_is(p, n, "grass", 0) || oot_al_word_is(p, n, "kusa", 1) || oot_al_word_is(p, n, "bush", 0)) grass = 1;
        if (oot_al_word_is(p, n, "heart", 1)) heart = 1;
        if (oot_al_word_is(p, n, "rupee", 1)) rupee = 1;
        prev_skull = oot_al_word_is(p, n, "skulltula", 0);
        first = 0;
        p = *e ? e + 1 : e;
    }
    return gs ? OOT_AL_K_GS : chest ? OOT_AL_K_CHEST : pot ? OOT_AL_K_POT : grass ? OOT_AL_K_GRASS : heart ? OOT_AL_K_HEART
         : (rupee || item) ? OOT_AL_K_ITEM : enemy ? OOT_AL_K_ENEMY : npc ? OOT_AL_K_NPC : OOT_AL_K_OBJECT;
}
/* "#rrggbb" (also "rrggbb"), or a kind's name (case ignored), as a colour: 1 done (*out the colour, with OOT_AL_COLOR_SET), 0 not one */
static inline int oot_al_color_parse(const char *t, unsigned *out) {
    if (!t) return 0;
    while (*t == ' ') t++;
    size_t n = strlen(t);
    while (n && t[n - 1] == ' ') n--;
    const char *h = t + (n && t[0] == '#');
    if (n - (size_t)(h - t) == 6) {
        unsigned v = 0;
        int ok = 1;
        for (int i = 0; i < 6 && ok; i++) {
            const char ch = h[i];
            if (!isxdigit((unsigned char)ch)) ok = 0;
            else v = v * 16 + (unsigned)(ch <= '9' ? ch - '0' : (ch | 0x20) - 'a' + 10);
        }
        if (ok) return *out = OOT_AL_COLOR_SET | v, 1;
    }
    for (int k = 0; k < OOT_AL_KINDS; k++)
        if (oot_al_word_is(t, n, oot_al_kind_name(k), 0)) return *out = oot_al_kind_color(k), 1;
    return 0;
}

/* ---- Per-hash label text, pushed from the bridge (`labels names`): a table placement hash -> short text, kept in the host until
   cleared or the game exits (it is not tied to a map). Open addressing, 2 slots per entry; a key is never 0 or all ones (those
   are not placements' hashes). The text is at most OOT_AL_NAME_LEN - 1 printable ASCII characters (a longer one is cut, anything
   else made "?" or a space), so the table is a plain struct: no allocation, copyable under the bridge's mutex. ---- */
#define OOT_AL_NAMES_MAX 4096   /* (entries) */
#define OOT_AL_NAME_SLOTS 8192   /* (a power of two, twice the entries) */
#define OOT_AL_NAME_LEN 96
typedef struct {
    int n;
    uint64_t key[OOT_AL_NAME_SLOTS];   /* (0: empty) */
    char text[OOT_AL_NAME_SLOTS][OOT_AL_NAME_LEN];
    unsigned color[OOT_AL_NAME_SLOTS];   /* (0: none; else OOT_AL_COLOR_SET | 0xRRGGBB) */
} OotAlNames;
static inline unsigned oot_al_names_slot(uint64_t k) { return (unsigned)((k * 0x9E3779B97F4A7C15ULL) >> 51) & (OOT_AL_NAME_SLOTS - 1); }
/* the text of a hash, or NULL */
static inline const char *oot_al_names_find(const OotAlNames *t, uint64_t k) {
    if (!t->n || !k) return NULL;
    for (unsigned i = oot_al_names_slot(k), c = 0; c < OOT_AL_NAME_SLOTS; i = (i + 1) & (OOT_AL_NAME_SLOTS - 1), c++) {
        if (t->key[i] == k) return t->text[i];
        if (!t->key[i]) return NULL;
    }
    return NULL;
}
/* the colour a hash was given (0: none, or not in the table) */
static inline unsigned oot_al_names_color(const OotAlNames *t, uint64_t k) {
    if (!t->n || !k) return 0;
    for (unsigned i = oot_al_names_slot(k), c = 0; c < OOT_AL_NAME_SLOTS; i = (i + 1) & (OOT_AL_NAME_SLOTS - 1), c++) {
        if (t->key[i] == k) return t->color[i];
        if (!t->key[i]) return 0;
    }
    return 0;
}
/* add or replace: 1 done, 0 refused (key 0 or all ones, or the table is full). color 0: none (a replaced entry loses its old one) */
static inline int oot_al_names_set_color(OotAlNames *t, uint64_t k, const char *text, unsigned color) {
    if (!k || k == ~0ULL) return 0;
    for (unsigned i = oot_al_names_slot(k), c = 0; c < OOT_AL_NAME_SLOTS; i = (i + 1) & (OOT_AL_NAME_SLOTS - 1), c++) {
        if (t->key[i] != k && t->key[i]) continue;
        if (!t->key[i]) {
            if (t->n >= OOT_AL_NAMES_MAX) return 0;
            t->key[i] = k, t->n++;
        }
        size_t o = 0;
        for (const unsigned char *p = (const unsigned char *)text; *p && o + 1 < OOT_AL_NAME_LEN; p++)
            t->text[i][o++] = *p < 0x20 ? ' ' : *p < 0x7f ? (char)*p : '?';
        t->text[i][o] = 0;
        t->color[i] = color;
        return 1;
    }
    return 0;
}
static inline int oot_al_names_set(OotAlNames *t, uint64_t k, const char *text) { return oot_al_names_set_color(t, k, text, 0); }
/* a hash as the table's key: decimal digits or 0x hex, whole text, fits 64 bits, not 0. 1 done */
static inline int oot_al_hash_parse(const char *t, uint64_t *out) {
    if (!t) return 0;
    int base = 10;
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) base = 16, t += 2;
    if (!*t) return 0;
    uint64_t v = 0;
    for (; *t; t++) {
        const int d = *t >= '0' && *t <= '9' ? *t - '0' : base == 16 && *t >= 'a' && *t <= 'f' ? *t - 'a' + 10 : base == 16 && *t >= 'A' && *t <= 'F' ? *t - 'A' + 10 : -1;
        if (d < 0 || v > (~0ULL - (uint64_t)d) / (uint64_t)base) return 0;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    *out = v;
    return v != 0;
}
/* One JSON string at *sp (the opening quote next), into o (cap with its end; the rest is dropped), the escapes as oot_al_names_parse
   takes them; *sp ends after the closing quote. 1 done, 0 not a string or not closed (err says) */
static inline int oot_al_json_string(const char **sp, char *o, size_t cap, char err[96]) {
    const char *s = *sp;
    if (*s++ != '"') return snprintf(err, 96, "a value is not a string"), 0;
    size_t n = 0;
    for (; *s != '"'; s++) {
        if (!*s) return snprintf(err, 96, "a string is not closed"), 0;
        char ch = *s;
        if (ch == '\\') {
            s++;
            if (*s == 'u') {
                unsigned u = 0;
                for (int k = 1; k <= 4; k++) {
                    const char h = s[k];
                    if (!isxdigit((unsigned char)h)) return snprintf(err, 96, "bad \\u escape"), 0;
                    u = u * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                }
                s += 4, ch = u < 0x7f && u >= 0x20 ? (char)u : '?';
            } else if (*s == 'n' || *s == 'r' || *s == 't' || *s == 'b' || *s == 'f') ch = ' ';
            else if (*s == '"' || *s == '\\' || *s == '/') ch = *s;
            else return snprintf(err, 96, "bad escape"), 0;
        }
        if (n + 1 < cap) o[n++] = ch;
    }
    o[n] = 0, *sp = s + 1;
    return 1;
}
/* A flat JSON object {"<hash>": "text" or {"text": "...", "color": "#rrggbb" or a kind's name}, ...} into *t (cleared first): keys decimal or 0x hex (a repeated hash: the last wins),
   values strings (escapes \" \\ \/ \b \f \n \r \t and \uXXXX, the last as ASCII or "?"). 1 done; 0 refused, with err naming why
   (and *t is left empty): not an object, a key that is not a hash, a value that is not a string, more than OOT_AL_NAMES_MAX
   hashes, text after the object */
static inline int oot_al_names_parse(const char *s, OotAlNames *t, char err[96]) {
    memset(t, 0, sizeof *t);
    err[0] = 0;
#define OAL_FAIL(...) do { snprintf(err, 96, __VA_ARGS__); memset(t, 0, sizeof *t); return 0; } while (0)
#define OAL_WS() while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++
    if (!s) OAL_FAIL("no text");
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;   /* (a UTF-8 byte order mark) */
    OAL_WS();
    if (*s++ != '{') OAL_FAIL("not a JSON object");
    OAL_WS();
    if (*s == '}') { s++; goto tail; }
    for (;;) {
        char key[40], val[OOT_AL_NAME_LEN * 2];
        unsigned color = 0;
        val[0] = 0;
        for (int pass = 0; pass < 2; pass++) {
            char *o = pass ? val : key;
            const size_t cap = pass ? sizeof val : sizeof key;
            OAL_WS();
            if (pass && *s == '{') {   /* (the object form: only "text" and "color", both strings) */
                s++;
                OAL_WS();
                if (*s == '}') s++;
                else for (;;) {
                    char name[16], cv[40];
                    OAL_WS();
                    if (!oot_al_json_string(&s, name, sizeof name, err)) OAL_FAIL("%s", err);
                    OAL_WS();
                    if (*s++ != ':') OAL_FAIL("a ':' is missing");
                    OAL_WS();
                    const int is_text = !strcmp(name, "text"), is_color = !strcmp(name, "color");
                    if (!is_text && !is_color) OAL_FAIL("a value's key is \"%.10s\": only text and color", name);
                    if (!oot_al_json_string(&s, is_text ? val : cv, is_text ? sizeof val : sizeof cv, err)) OAL_FAIL("%s", err);
                    if (is_color && cv[0] && !oot_al_color_parse(cv, &color)) OAL_FAIL("color \"%.20s\" is not #rrggbb or a kind (chest pot grass gs heart item enemy npc object scenery)", cv);
                    OAL_WS();
                    if (*s == ',') { s++; continue; }
                    if (*s++ == '}') break;
                    OAL_FAIL("a ',' or '}' is missing");
                }
                break;
            }
            if (*s++ != '"') OAL_FAIL(pass ? "a value is not a string" : "a key is not a string");
            size_t n = 0;
            for (; *s != '"'; s++) {
                if (!*s) OAL_FAIL("a string is not closed");
                char ch = *s;
                if (ch == '\\') {
                    s++;
                    if (*s == 'u') {
                        unsigned u = 0;
                        for (int k = 1; k <= 4; k++) {
                            const char h = s[k];
                            if (!isxdigit((unsigned char)h)) OAL_FAIL("bad \\u escape");
                            u = u * 16 + (unsigned)(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                        }
                        s += 4, ch = u < 0x7f && u >= 0x20 ? (char)u : '?';
                    } else if (*s == 'n' || *s == 'r' || *s == 't' || *s == 'b' || *s == 'f') ch = ' ';
                    else if (*s == '"' || *s == '\\' || *s == '/') ch = *s;
                    else OAL_FAIL("bad escape");
                }
                if (n + 1 < cap) o[n++] = ch;
                else if (!pass) OAL_FAIL("a key is too long");   /* (a value beyond the room is dropped: the table cuts it anyway) */
            }
            o[n] = 0, s++;
            if (!pass) {
                OAL_WS();
                if (*s++ != ':') OAL_FAIL("a ':' is missing");
            }
        }
        uint64_t h;
        if (!oot_al_hash_parse(key, &h)) OAL_FAIL("key \"%.30s\" is not a hash (decimal or 0x hex, not 0)", key);
        if (!oot_al_names_set_color(t, h, val, color)) OAL_FAIL("hash \"%.30s\" refused (all ones) or more than %d entries", key, OOT_AL_NAMES_MAX);
        OAL_WS();
        if (*s == ',') {
            s++;
            continue;
        }
        if (*s++ == '}') break;
        OAL_FAIL("a ',' or '}' is missing");
    }
tail:
    OAL_WS();
    if (*s) OAL_FAIL("text after the object");
    return 1;
#undef OAL_WS
#undef OAL_FAIL
}

/* The same table from TSV: one line per hash, "<decimal or 0x hex hash>TAB<text>[TAB<#rrggbb or a kind's name>]" (the text may already start with the id: the label then
   does not repeat it); blank lines and lines starting '#' skipped, CR before the newline ignored, a line with no tab or a bad hash
   refused (err names the line). 1 done, as oot_al_names_parse */
static inline int oot_al_names_parse_tsv(const char *s, OotAlNames *t, char err[96]) {
    memset(t, 0, sizeof *t);
    err[0] = 0;
    if (!s) return snprintf(err, 96, "no text"), 0;
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s += 3;
    for (int line = 1; *s; line++) {
        const char *e = s;
        while (*e && *e != '\n') e++;
        const char *end = e;
        if (end > s && end[-1] == '\r') end--;
        if (end > s && *s != '#') {
            const char *tab = s;
            while (tab < end && *tab != '\t') tab++;
            char key[40], val[OOT_AL_NAME_LEN * 2], col[40];
            uint64_t h;
            unsigned color = 0;
            if (tab == end || tab - s >= (long)sizeof key) return memset(t, 0, sizeof *t), snprintf(err, 96, "line %d: no TAB after the hash", line), 0;
            memcpy(key, s, (size_t)(tab - s)), key[tab - s] = 0;
            size_t n = (size_t)(end - tab - 1);
            if (n >= sizeof val) n = sizeof val - 1;
            memcpy(val, tab + 1, n), val[n] = 0;
            col[0] = 0;
            char *t2 = strchr(val, '\t');   /* (an optional third column: #rrggbb or a kind's name) */
            if (t2) {
                *t2++ = 0;
                snprintf(col, sizeof col, "%s", t2);
                char *t3 = strchr(col, '\t');
                if (t3) *t3 = 0;
                if (col[0] && !oot_al_color_parse(col, &color)) return memset(t, 0, sizeof *t), snprintf(err, 96, "line %d: color \"%.20s\" is not #rrggbb or a kind", line, col), 0;
            }
            if (!oot_al_hash_parse(key, &h)) return memset(t, 0, sizeof *t), snprintf(err, 96, "line %d: \"%.20s\" is not a hash", line, key), 0;
            if (!oot_al_names_set_color(t, h, val, color)) return memset(t, 0, sizeof *t), snprintf(err, 96, "line %d: hash refused or more than %d entries", line, OOT_AL_NAMES_MAX), 0;
        }
        s = *e ? e + 1 : e;
    }
    return 1;
}
/* either form: JSON when the first character (after a byte order mark and white space) is '{', else TSV */
static inline int oot_al_names_load(const char *s, OotAlNames *t, char err[96]) {
    const char *p = s ? s : "";
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return *p == '{' ? oot_al_names_parse(s, t, err) : oot_al_names_parse_tsv(s, t, err);
}

#define OOT_AL_SHOW 80   /* (a label with the table's text: most characters; long enough for a few words, short enough to read at a distance) */
/* cut text in place to lim characters, ending ".." when it was longer */
static inline void oot_al_cut(char *t, size_t lim) {
    if (strlen(t) <= lim) return;
    t[lim] = 0;
    if (lim > 2) t[lim - 1] = t[lim - 2] = '.';
}
/* A floating label's text, into out (cap at most the renderer's 96 with its end; a cut one ends "..").
   A placed actor (have and a placement hash):
     in `names` (may be NULL): "<id> <text>", the id in fmt (not repeated when the text starts with the id), the actor's name left out, at most OOT_AL_SHOW characters (with_hash 0:
       the text alone);
     else with_hash: "Name  <id>" (two spaces), the name cut to leave room for the whole id;
     else: the name alone.
   Anything else (run-time actors): the name alone. */
static inline void oot_al_label_text2(const char *name, int have, uint64_t hash, int with_hash, int fmt, const OotAlNames *names, char *out, size_t cap) {
    if (!cap) return;
    char id[48], full[200];
    const size_t lim = cap - 1;
    if (!oot_al_placed(have, hash)) {
        snprintf(full, sizeof full, "%s", name);
        oot_al_cut(full, lim);
    } else {
        const char *text = names ? oot_al_names_find(names, hash) : NULL;
        oot_al_id_text(hash, fmt, id);
        if (text) {
            char dec[24], hex[24];
            snprintf(dec, sizeof dec, "%llu", (unsigned long long)hash), snprintf(hex, sizeof hex, "%#llx", (unsigned long long)hash);
            const int has_id = !strncmp(text, dec, strlen(dec)) || !strncmp(text, hex, strlen(hex));   /* (the table's text is already "<id> ...") */
            if (with_hash && !has_id) snprintf(full, sizeof full, "%s %s", id, text);
            else if (with_hash) snprintf(full, sizeof full, "%s", text);
            else snprintf(full, sizeof full, "%s", text);
            oot_al_cut(full, lim < OOT_AL_SHOW ? lim : OOT_AL_SHOW);
        } else if (with_hash) {
            const size_t idl = strlen(id), room = lim > idl + 2 ? lim - idl - 2 : 0;
            char nm[96];
            snprintf(nm, sizeof nm, "%s", name);
            oot_al_cut(nm, room);
            snprintf(full, sizeof full, "%s  %s", nm, id);
        } else {
            snprintf(full, sizeof full, "%s", name);
            oot_al_cut(full, lim);
        }
    }
    snprintf(out, cap, "%s", full);
}
/* The label's colour (0: the renderer's own): mode OOT_AL_COLORS_KIND: the table's colour for a placed actor's hash when it has one,
   else the kind's from the name; OOT_AL_COLORS_OFF: none */
enum { OOT_AL_COLORS_OFF, OOT_AL_COLORS_KIND };
static inline unsigned oot_al_label_color(const char *name, int have, uint64_t hash, int mode, const OotAlNames *names) {
    if (mode != OOT_AL_COLORS_KIND) return 0;
    const unsigned c = names && oot_al_placed(have, hash) ? oot_al_names_color(names, hash) : 0;
    return c ? c : oot_al_kind_color(oot_al_kind(name));
}
/* "kind" or "off" (case ignored) as a colours mode; -1 when it is neither */
static inline int oot_al_colors_parse(const char *t) {
    if (!t) return -1;
    if (oot_al_word_is(t, strlen(t), "kind", 0)) return OOT_AL_COLORS_KIND;
    if (oot_al_word_is(t, strlen(t), "off", 0)) return OOT_AL_COLORS_OFF;
    return -1;
}
static inline const char *oot_al_colors_name(int m) { return m == OOT_AL_COLORS_OFF ? "off" : "kind"; }
/* (named_only) whether a row's actor is placed and its hash is in the table */
static inline int oot_al_is_named(const OotAlNames *names, int have, uint64_t hash) {
    return names && oot_al_placed(have, hash) && oot_al_names_find(names, hash) != NULL;
}
/* The original: "Name  0x<hash>" for a placed actor (with_hash), else the name alone */
static inline void oot_al_label_text(const char *name, int have, uint64_t hash, int with_hash, char *out, size_t cap) {
    oot_al_label_text2(name, have, hash, with_hash, OOT_AL_FMT_HEX, NULL, out, cap);
}

/* One labelled actor, from the game side (hos_main.c oot_labels_tick) to the bridge (host/control_radar.inc): its place (actor
   +0x31c), its distance to Link, its name (actor +0x260) and placement hash (have 0: not read) */
typedef struct {
    float x, y, z, dist;
    char name[64];
    unsigned long long hash;
    int have;
} OotAlRow;
#define OOT_AL_LIFT 0.5f   /* (the label's preferred point, metres above the actor's place: its feet) */

/* A world point through the gameplay view (view: 3x4, rows right, up and back with their translations, world to camera, the
   camera looking down -z; fov: vertical, radians; aspect: the picture's width over its height) to the picture: u across, v down,
   both shares of the picture (0..1 in it; the picture of that aspect fitted in the middle of the window), *depth in front of the
   eye (metres) and *dist from it. 0 when the point is not in front of the eye (depth 0.1 or less) or the view is not usable */
static inline int oot_al_project(const float v[12], float fov, float aspect, float x, float y, float z, float *u, float *w, float *depth,
                                 float *dist) {
    if (!(fov > 0.01f && fov < 3.0f) || !(aspect > 0.1f)) return 0;
    const float cx = v[0] * x + v[1] * y + v[2] * z + v[3], cy = v[4] * x + v[5] * y + v[6] * z + v[7], cz = v[8] * x + v[9] * y + v[10] * z + v[11];
    *depth = -cz, *dist = sqrtf(cx * cx + cy * cy + cz * cz);
    if (!(*depth > 0.1f)) return 0;
    const float ty = tanf(fov * 0.5f), tx = ty * aspect;
    *u = 0.5f + 0.5f * cx / (*depth * tx), *w = 0.5f - 0.5f * cy / (*depth * ty);
    return isfinite(*u) && isfinite(*w);
}
/* Where an actor's label goes. The heights tried above its place (its feet): OOT_AL_LIFT first, then 1.0, 0, 1.5, 2.0 m, the first
   inside the picture wins (an actor whose feet are off the picture while its body is on it is still labelled). None inside but one
   in front of the eye within half a picture of it: clamped to the picture's edge (kind 2; the body is near the edge, a big actor
   close to the camera). Returns 1 inside, 2 at the edge, 0 not drawn; *u *w as oot_al_project, *lift the height used */
enum { OOT_AL_OFF, OOT_AL_IN, OOT_AL_EDGE };
static inline int oot_al_anchor(const float v[12], float fov, float aspect, float x, float y, float z, float range, float *u, float *w,
                                float *lift) {
    static const float lifts[5] = {OOT_AL_LIFT, 1.0f, 0.0f, 1.5f, 2.0f};
    int edge = 0;
    float eu = 0, ew = 0, el = 0;
    for (int i = 0; i < 5; i++) {
        float pu, pw, depth, dist;
        if (!oot_al_project(v, fov, aspect, x, y + lifts[i], z, &pu, &pw, &depth, &dist) || !(dist <= range)) continue;
        if (pu >= 0.0f && pu <= 1.0f && pw >= 0.0f && pw <= 1.0f) return *u = pu, *w = pw, *lift = lifts[i], OOT_AL_IN;
        if (!edge && pu > -0.5f && pu < 1.5f && pw > -0.5f && pw < 1.5f) edge = 1, eu = pu, ew = pw, el = lifts[i];
    }
    if (!edge) return OOT_AL_OFF;
    *u = eu < 0.02f ? 0.02f : eu > 0.98f ? 0.98f : eu;
    *w = ew < 0.04f ? 0.04f : ew > 0.98f ? 0.98f : ew;
    *lift = el;
    return OOT_AL_EDGE;
}

/* Nearest first: candidates (an index and the squared distance) sorted by distance, then index (a stable order for ties) */
typedef struct { float d2; int i; } OotAlNear;
static inline int oot_al_near_cmp(const void *a, const void *b) {
    const OotAlNear *x = (const OotAlNear *)a, *y = (const OotAlNear *)b;
    if (x->d2 < y->d2) return -1;
    if (x->d2 > y->d2) return 1;
    return (x->i > y->i) - (x->i < y->i);
}
static inline void oot_al_sort(OotAlNear *v, int n) {
    if (n > 1) qsort(v, (size_t)n, sizeof *v, oot_al_near_cmp);
}
