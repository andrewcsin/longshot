/* (longshot) mods-trust.json, the player's yes to a mod's code and to the unsafe tier: host/mods_trust.h. */
#include "mods_trust.h"
#include "mod_json.h"
#include "mods_list.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>   /* (_chsize_s, _fileno) */
#else
#include <unistd.h>   /* (ftruncate, fileno) */
#endif

const char *const mods_trust_unsafe_names[] = {"memory.read", "memory.write", "hooks.unsafe", "native", "exefs", NULL};

static int sep(char c) { return c == '/' || c == '\\'; }
/* whether a (n bytes) and b are one path, separators alike (Windows: any case) */
static int same_path(const char *a, size_t n, const char *b) {
    while (n && sep(a[n - 1])) n--;
    size_t m = strlen(b);
    while (m && sep(b[m - 1])) m--;
    if (n != m) return 0;
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
#ifdef _WIN32
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
#endif
        if (!(x == y || (sep(x) && sep(y)))) return 0;
    }
    return 1;
}

int mods_trust_path(const char *list_path, const char *game_dir, char *out, size_t cap) {
    if (!list_path || !*list_path) return 0;
    const size_t n = strlen(list_path);
    size_t base = n;
    while (base && !sep(list_path[base - 1])) base--;   /* (the list's name starts here; its folder is before) */
    const char *name = list_path + base;
    const size_t k = strlen(name), keep = k > 5 && !strcmp(name + k - 5, ".json") ? k - 5 : k;
    if (game_dir && *game_dir && base >= 6) {   /* (in the game folder's user/: the game folder's own file) */
        const size_t dir = base - 1;   /* (the folder, without its separator) */
        size_t g = dir;
        while (g && !sep(list_path[g - 1])) g--;
        const int user = dir - g == 4 && !memcmp(list_path + g, "user", 4);
        if (user && g && same_path(list_path, g - 1, game_dir)) {
            size_t gl = strlen(game_dir);
            while (gl && sep(game_dir[gl - 1])) gl--;
            return snprintf(out, cap, "%.*s%c%.*s%s", (int)gl, game_dir, list_path[dir], (int)keep, name, MODS_TRUST_SUFFIX) < (int)cap;
        }
    }
    return snprintf(out, cap, "%.*s%.*s%s", (int)base, list_path, (int)keep, name, MODS_TRUST_SUFFIX) < (int)cap;
}

int mods_trust_unsafe(const char *permission) {
    for (int i = 0; permission && mods_trust_unsafe_names[i]; i++)
        if (!strcmp(permission, mods_trust_unsafe_names[i])) return 1;
    return 0;
}

int mods_trust_id_ok(const char *id) {
    const size_t n = id ? strlen(id) : 0;
    if (!n || n > 600 || !mods_list_utf8(id)) return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)id[i] < 0x20 || id[i] == 0x7f) return 0;
    return 1;
}

int mods_trust_value_ok(const char *key, const char *value) {
    if (!key || !value) return 0;
    if (!strcmp(key, "accepted")) {
        if (strlen(value) != 7 + 64 || strncmp(value, "sha256:", 7)) return 0;
        for (const char *p = value + 7; *p; p++)
            if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return 0;
        return 1;
    }
    if (strcmp(key, "granted")) return 0;
    char why[64];
    ModJson *v = mod_json_parse(value, strlen(value), why, sizeof why);
    int ok = v && v->type == MOD_JSON_ARRAY;
    for (const ModJson *e = ok ? v->child : NULL; e && ok; e = e->next) {
        ok = e->type == MOD_JSON_STRING && mods_trust_unsafe(e->str);
        for (const ModJson *f = v->child; ok && f != e; f = f->next) ok = strcmp(f->str, e->str) != 0;
    }
    mod_json_free(v);
    return ok;
}

char *mods_trust_edit(const char *text, size_t len, const char *id, const char *key, const char *value, size_t *out_len,
                      const char **why) {
    static const char *const bad_value = "the value is not one the key takes";
    if (!mods_trust_id_ok(id)) return *why = "not a mod's id", NULL;
    if (!mods_trust_value_ok(key, value)) return *why = bad_value, NULL;
    ModsList list;
    memset(&list, 0, sizeof list);
    if (text && len && !mods_list_parse(&list, text, len, why)) return NULL;
    int e = 0;
    while (e < list.nmods && strcmp(list.mods[e].id, id)) e++;   /* (an id twice: its first entry counts) */
    if (e == list.nmods) {
        ModsListMod *grown = (ModsListMod *)realloc(list.mods, sizeof *grown * (size_t)(list.nmods + 1));
        const size_t k = strlen(id) + 1;
        char *own = grown ? (char *)malloc(k) : NULL;
        if (grown) list.mods = grown;
        if (!own) {
            mods_list_free(&list);
            return *why = "out of memory", NULL;
        }
        memcpy(own, id, k);
        list.mods[list.nmods++] = (ModsListMod){own, 1, NULL, 0};
    }
    const int set = !strcmp(key, "accepted") ? mods_list_mod_set_string(&list.mods[e], key, value)
                                             : mods_list_mod_set_raw(&list.mods[e], key, value);
    char *out = set ? mods_list_write_trust(&list, out_len) : NULL;
    mods_list_free(&list);
    if (!out) *why = "out of memory";
    return out;
}

/* the names of a "granted" array (JSON text) that are (want 1) or are not (want 0) the trust file's, after k bytes of out */
static void names_into(const char *json, int want, char **out, size_t *k, size_t *cap) {
    if (!json) return;
    char why[64];
    ModJson *v = mod_json_parse(json, strlen(json), why, sizeof why);
    for (const ModJson *e = v && v->type == MOD_JSON_ARRAY ? v->child : NULL; e && *out; e = e->next) {
        if (e->type != MOD_JSON_STRING || mods_trust_unsafe(e->str) != want || !*e->str) continue;
        int plain = 1;
        for (const unsigned char *p = (const unsigned char *)e->str; *p && plain; p++) plain = *p >= 0x20 && *p != '"' && *p != '\\' && *p != 0x7f;
        if (!plain) continue;
        char quoted[1024];
        if (snprintf(quoted, sizeof quoted, "\"%s\"", e->str) >= (int)sizeof quoted || strstr(*out, quoted)) continue;
        const size_t n = strlen(quoted) + 1;
        if (*k + n + 2 > *cap) {
            const size_t grown_cap = (*cap + n + 2) * 2;
            char *grown = (char *)realloc(*out, grown_cap);
            if (!grown) {
                free(*out);
                *out = NULL;
                break;
            }
            *out = grown, *cap = grown_cap;
        }
        *k += (size_t)snprintf(*out + *k, *cap - *k, "%s%s", *k > 1 ? "," : "", quoted);
    }
    mod_json_free(v);
}

char *mods_trust_granted(const char *listed, const char *trusted) {
    if (!listed && !trusted) return NULL;
    size_t cap = 256, k = 1;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    out[0] = '[', out[1] = 0;
    names_into(listed, 0, &out, &k, &cap);
    if (out) names_into(trusted, 1, &out, &k, &cap);
    if (out) snprintf(out + k, cap - k, "]");
    return out;
}

size_t mods_trust_request(char *out, size_t cap, const char *id, const char *key, const char *value) {
    const size_t a = strlen(id) + 1, b = strlen(key) + 1, c = strlen(value) + 1;
    if (a + b + c > cap) return 0;
    memcpy(out, id, a), memcpy(out + a, key, b), memcpy(out + a + b, value, c);
    return a + b + c;
}

/* Whether setting id's key to value in the file's text (len bytes; none yet: empty) only narrows what it holds: "accepted" the
   hash it has already; "granted" names it grants id already, each. Anything else would widen it (audit N7) */
static int narrows(const char *text, size_t len, const char *id, const char *key, const char *value) {
    ModsList list;
    memset(&list, 0, sizeof list);
    const char *bad = NULL;
    if (text && len && !mods_list_parse(&list, text, len, &bad)) return 0;
    const ModsListMod *e = NULL;
    for (int i = 0; i < list.nmods && !e; i++)   /* (an id twice: its first entry counts, as mods_trust_edit edits) */
        if (!strcmp(list.mods[i].id, id)) e = &list.mods[i];
    int ok = 0;
    if (!strcmp(key, "accepted")) {
        char had[96];
        ok = e && mods_list_mod_string(e, "accepted", had, sizeof had) == 1 && !strcmp(had, value);
    } else {
        const char *had = NULL;
        for (int x = 0; e && x < e->nextra; x++)
            if (!strcmp(e->extra[x].key, "granted")) had = e->extra[x].value;
        char why_[64];
        ModJson *want = mod_json_parse(value, strlen(value), why_, sizeof why_);
        ModJson *have = had ? mod_json_parse(had, strlen(had), why_, sizeof why_) : NULL;
        ok = want && want->type == MOD_JSON_ARRAY;
        for (const ModJson *w = ok ? want->child : NULL; w && ok; w = w->next) {
            int found = 0;
            for (const ModJson *h = have && have->type == MOD_JSON_ARRAY ? have->child : NULL; h && !found; h = h->next)
                found = h->type == MOD_JSON_STRING && w->type == MOD_JSON_STRING && !strcmp(h->str, w->str);
            ok = found;
        }
        mod_json_free(want), mod_json_free(have);
    }
    mods_list_free(&list);
    return ok;
}

int mods_trust_record(const char *path, const void *payload, size_t n, char *why, size_t cap) {
    const char *p = (const char *)payload, *part[3];
    size_t at = 0;
    for (int i = 0; i < 3; i++) {   /* (three strings, each ended by its 0, and nothing after them) */
        const char *end = at < n ? (const char *)memchr(p + at, 0, n - at) : NULL;
        if (!end) return snprintf(why, cap, "not three strings"), 1;
        part[i] = p + at;
        at = (size_t)(end - p) + 1;
    }
    if (at != n) return snprintf(why, cap, "bytes after the three strings"), 1;
    if (!mods_trust_id_ok(part[0])) return snprintf(why, cap, "not a mod's id"), 1;
    if (!mods_trust_value_ok(part[1], part[2])) return snprintf(why, cap, "not a key and value the trust file takes"), 1;
    if (!path || !*path) return snprintf(why, cap, "no trust file was named at the start"), 2;
    FILE *f = fopen(path, "rb");
    char *text = NULL;
    size_t len = 0;
    if (f) {   /* (a file of MODS_LIST_MAX or more is no list: refused, never written over) */
        text = (char *)malloc(MODS_LIST_MAX);
        len = text ? fread(text, 1, MODS_LIST_MAX, f) : 0;
        fclose(f);
        if (!text || len >= MODS_LIST_MAX) return free(text), snprintf(why, cap, "the trust file cannot be read"), 2;
    }
    /* (the broker's client is the confined game, which may have been taken over: it takes a grant back, and never accepts
       code or grants the unsafe tier for a later start that is not confined. Those the launcher writes, or a game that is
       not confined, itself) */
    if (!narrows(text, len, part[0], part[1], part[2])) {
        free(text);
        return snprintf(why, cap, "%.200s: %s refused: a confined game takes a grant back, and never accepts code or grants "
                        "the unsafe tier (the launcher, or a start with no script mod on, keeps those)", part[0], part[1]), 1;
    }
    const char *bad = "";
    size_t out_len = 0;
    char *out = mods_trust_edit(text, len, part[0], part[1], part[2], &out_len, &bad);
    free(text);
    if (!out) return snprintf(why, cap, "%s", bad), 2;
    const int ok = mods_trust_write_file(path, out, out_len);
    free(out);
    if (!ok) return snprintf(why, cap, "the trust file cannot be written"), 2;
    snprintf(why, cap, "%.200s: %s kept", part[0], part[1]);
    return 0;
}

int mods_trust_write_file(const char *path, const char *text, size_t len) {
    FILE *f = fopen(path, "r+b");   /* (in place: the sandbox's rule on the file holds) */
    if (!f) f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(text, 1, len, f) == len && fflush(f) == 0;
#ifdef _WIN32
    ok = ok && _chsize_s(_fileno(f), (long long)len) == 0;
#else
    ok = ok && ftruncate(fileno(f), (off_t)len) == 0;
#endif
    return fclose(f) == 0 && ok;
}
