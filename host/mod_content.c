/* (longshot) The content stage's declarations, names and outputs: host/mod_content.h has the rules. */
#include "mod_content.h"
#include "mod_ainb_add.h"
#include "mod_json.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define strdup _strdup   /* (the C runtime's own name: the Windows build links without oldnames.lib, issue 439) */
#endif

/* ---- names */
static uint32_t fnv32(const char *s) {
    uint32_t h = 0x811c9dc5u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x01000193u;
    return h;
}
static uint64_t fnv64_part(uint64_t h, const char *s) {   /* (the text and a NUL after it) */
    for (;; s++) {
        h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
        if (!*s) return h;
    }
}

void mod_content_word(const char *mod_id, char *out) { snprintf(out, 10, "M%08x", (unsigned)fnv32(mod_id)); }

uint64_t mod_content_place_hash(const char *mod_id, const char *file, const char *id) {
    uint64_t h = fnv64_part(0xcbf29ce484222325ull, "longshot content place");
    return fnv64_part(fnv64_part(fnv64_part(h, mod_id), file), id);
}

int mod_content_id_ok(const char *id) {
    const size_t n = id ? strlen(id) : 0;
    if (!n || n > MOD_CONTENT_ID || !((id[0] >= 'A' && id[0] <= 'Z') || (id[0] >= 'a' && id[0] <= 'z'))) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((id[i] >= 'A' && id[i] <= 'Z') || (id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9'))) return 0;
    return 1;
}

/* a game actor's or file's name part: letters, digits and '_', 1 to 63 bytes */
static int game_name_ok(const char *s) {
    const size_t n = s ? strlen(s) : 0;
    if (!n || n >= MOD_CONTENT_NAME) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return 0;
    return 1;
}

/* ---- text out */
typedef struct { char *p; size_t n, cap; int bad; } Buf;
static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        while (cap < b->n + n + 1) cap *= 2;
        char *g = (char *)realloc(b->p, cap);
        if (!g) {
            b->bad = 1;
            return;
        }
        b->p = g, b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void putf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (k > 0) put(b, tmp, (size_t)k < sizeof tmp ? (size_t)k : sizeof tmp - 1);
}
static void put_str(Buf *b, const char *s) {   /* a JSON string */
    puts_(b, "\"");
    for (; *s; s++) {
        const unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') putf(b, "\\%c", ch);
        else if (ch == '\n') puts_(b, "\\n");
        else if (ch < 0x20) putf(b, "\\u%04x", ch);
        else put(b, s, 1);
    }
    puts_(b, "\"");
}

/* ---- the declarations */
enum { K_ITEM, K_ACTOR, K_MODEL, K_PLACE, K_TEXT, K_FLAG, K_TREE, K_CHANGE, K_COUNT };
static const char *const kinds[K_COUNT] = {"item", "actor", "model", "place", "text", "flag", "tree", "change"};
#define NO_ID(k) ((k) == K_TEXT || (k) == K_CHANGE)   /* (a text is named by its label, a change by the placement's id) */

typedef struct {
    int kind;
    char id[MOD_CONTENT_ID + 1];
    char name[MOD_CONTENT_NAME];   /* its result: a game name, a placement id, a label */
    char *def;                     /* its JSON text, as given */
    size_t len;
    ModJson *json;
} Decl;

struct ModContent {
    char *mod, *lang;
    char word[10];
    Decl *v;
    int n, cap;
};

ModContent *mod_content_new(const char *mod_id, const char *default_language) {
    ModContent *c = (ModContent *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->mod = strdup(mod_id ? mod_id : "");
    c->lang = strdup(default_language ? default_language : "");
    if (!c->mod || !c->lang) {
        mod_content_free(c);
        return NULL;
    }
    mod_content_word(c->mod, c->word);
    return c;
}

void mod_content_free(ModContent *c) {
    if (!c) return;
    for (int i = 0; i < c->n; i++) free(c->v[i].def), mod_json_free(c->v[i].json);
    free(c->v), free(c->mod), free(c->lang);
    free(c);
}

int mod_content_count(const ModContent *c) { return c ? c->n : 0; }
int mod_content_entry(const ModContent *c, int i, const char **kind, const char **id, const char **name) {
    if (!c || i < 0 || i >= c->n) return 0;
    if (kind) *kind = kinds[c->v[i].kind];
    if (id) *id = c->v[i].id;
    if (name) *name = c->v[i].name;
    return 1;
}

const char *mod_content_bind(const ModContent *c, int i) {
    if (!c || i < 0 || i >= c->n || c->v[i].kind != K_FLAG) return NULL;
    const ModJson *b = mod_json_get(c->v[i].json, "bind");
    return b && b->type == MOD_JSON_STRING ? b->str : NULL;
}

const char *mod_content_script(const ModContent *c, int i, int k) {
    if (!c || i < 0 || i >= c->n || c->v[i].kind > K_ACTOR) return NULL;
    const ModJson *s = mod_json_get(c->v[i].json, "scripts");
    for (const ModJson *m = s && s->type == MOD_JSON_ARRAY ? s->child : NULL; m; m = m->next)
        if (!k--) return m->type == MOD_JSON_STRING ? m->str : NULL;
    return NULL;
}

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static const Decl *find_decl(const ModContent *c, int kind, const char *by_name) {   /* kind -1: an item or an actor */
    for (int i = 0; i < c->n; i++)
        if ((kind < 0 ? c->v[i].kind <= K_ACTOR : c->v[i].kind == kind) && !strcmp(c->v[i].name, by_name)) return &c->v[i];
    return NULL;
}

/* every key of obj one of known (NULL-terminated): 1, or 0 with why naming the first other */
static int only(const ModJson *obj, const char *const *known, const char *what, char *why, size_t cap) {
    for (const ModJson *m = obj->child; m; m = m->next) {
        int ok = 0;
        for (const char *const *k = known; *k && !ok; k++) ok = !strcmp(m->key, *k);
        if (!ok) return say(why, cap, "%s has the field \"%.40s\", which it does not take", what, m->key);
    }
    return 1;
}

static const char *str_field(const ModJson *obj, const char *key) {
    const ModJson *v = mod_json_get(obj, key);
    return v && v->type == MOD_JSON_STRING ? v->str : NULL;
}

/* a localized text: a string, or an object of language: string */
static int localized_ok(const ModJson *v, const char *what, char *why, size_t cap) {
    if (!v) return 1;
    if (v->type == MOD_JSON_STRING && strlen(v->str) > 16384) return say(why, cap, "%s is at most 16384 bytes", what);
    if (v->type != MOD_JSON_STRING && (v->type != MOD_JSON_OBJECT || !v->count))
        return say(why, cap, "%s is a string, or an object of language: string", what);
    for (const ModJson *m = v->child; m; m = m->next) {
        if (m->type != MOD_JSON_STRING || strlen(m->str) > 16384) return say(why, cap, "%s's \"%.20s\" is not a string of at most 16384 bytes", what, m->key);
        if (!*m->key || strlen(m->key) > 16) return say(why, cap, "%s has a language \"%.20s\" that is no language's code", what, m->key);
    }
    for (const char *p = v->type == MOD_JSON_STRING ? v->str : ""; *p; p++)
        if ((unsigned char)*p < 0x20 && *p != '\n') return say(why, cap, "%s holds a control character", what);
    for (const ModJson *m = v->type == MOD_JSON_OBJECT ? v->child : NULL; m; m = m->next)
        for (const char *p = m->str; *p; p++)
            if ((unsigned char)*p < 0x20 && *p != '\n') return say(why, cap, "%s holds a control character", what);
    return 1;
}

/* an object of path: value (a component's, a row's): each path a JSON pointer's parts */
static int paths_ok(const ModJson *v, const char *what, char *why, size_t cap) {
    if (!v) return 1;
    if (v->type != MOD_JSON_OBJECT) return say(why, cap, "%s is an object of paths and values", what);
    for (const ModJson *m = v->child; m; m = m->next) {
        const char *k = m->key[0] == '/' ? m->key + 1 : m->key;
        if (!*k || strstr(k, "//") || k[strlen(k) - 1] == '/' || strlen(k) > 256)
            return say(why, cap, "%s's path \"%.60s\" is not a path (parts between '/')", what, m->key);
        for (const char *p = k; *p; p++)
            if ((unsigned char)*p < 0x20 || *p == '"' || *p == '\\') return say(why, cap, "%s's path \"%.60s\" holds a character a path does not", what, m->key);
    }
    return 1;
}

static const char *const tables[] = {"ActorInfo", "GameActorInfo", "PouchActorInfo"};

static int file_ok(const char *f);
static int tail(const char *s, const char *t);
static const char *leaf(const char *p);

/* a component's name as written ("Life", "LifeRef", "CppExecutorParam") without its "Ref", for telling one named twice */
static void ref_stem(const char *k, char *out, size_t cap) {
    const size_t n = strlen(k);
    snprintf(out, cap, "%.*s", (int)(n > 3 && !strcmp(k + n - 3, "Ref") ? n - 3 : n), k);
}
static int ref_ok(const char *k) { return game_name_ok(k) && !strchr(k, '_') && strlen(k) < 72; }

/* a scripted component's name: two parts or more between '.', each a letter then letters, digits, '_' and '-'; 3 to 64
   bytes ("mymod.Flee") */
static int script_name_ok(const char *s) {
    const size_t n = s ? strlen(s) : 0;
    if (n < 3 || n > 64 || !strchr(s, '.')) return 0;
    for (const char *p = s; *p;) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) return 0;
        while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-') p++;
        if (*p && *p != '.') return 0;
        if (*p == '.' && !*++p) return 0;
    }
    return 1;
}

/* the names of components an actor changes, adds and removes: each once */
typedef struct { char v[2 * 64 + 32 + 2][72]; int n; } Seen;
static int seen_once(Seen *s, const char *ref, const char *what, char *why, size_t cap) {
    char stem[72];
    ref_stem(ref, stem, sizeof stem);
    for (int k = 0; k < s->n; k++)
        if (!strcmp(s->v[k], stem)) return say(why, cap, "%s names the component %s twice", what, stem);
    if (s->n < (int)(sizeof s->v / sizeof *s->v)) snprintf(s->v[s->n++], sizeof s->v[0], "%s", stem);
    return 1;
}

/* an actor's components (and params), add, remove and scripts: assets/modding/docs/content.md#components */
static int kit_ok(const ModJson *d, const char *what, char *why, size_t cap) {
    Seen seen = {.n = 0};
    static const char *const lists[2] = {"params", "components"};
    for (int l = 0; l < 2; l++) {
        const ModJson *v = mod_json_get(d, lists[l]);
        if (v && v->type != MOD_JSON_OBJECT) return say(why, cap, "%s's \"%s\" is an object of components", what, lists[l]);
        if (v && v->count > 64) return say(why, cap, "%s's \"%s\" changes at most 64 components", what, lists[l]);
        for (const ModJson *m = v ? v->child : NULL; m; m = m->next) {
            if (!ref_ok(m->key))
                return say(why, cap, "%s's %s: \"%.40s\" is no component's reference (PouchContentRef)", what, lists[l], m->key);
            char w[100];
            snprintf(w, sizeof w, "%s's %s.%.40s", what, lists[l], m->key);
            if (!paths_ok(m, w, why, cap) || !seen_once(&seen, m->key, what, why, cap)) return 0;
        }
    }
    const ModJson *add = mod_json_get(d, "add"), *rem = mod_json_get(d, "remove"), *scripts = mod_json_get(d, "scripts");
    if (add && (add->type != MOD_JSON_ARRAY || add->count > 32)) return say(why, cap, "%s's \"add\" is a list of at most 32 components", what);
    for (const ModJson *a = add ? add->child : NULL; a; a = a->next) {
        static const char *const known[] = {"ref", "file", "from", NULL};
        if (a->type != MOD_JSON_OBJECT) return say(why, cap, "%s's \"add\" holds { ref, file } or { ref, from }", what);
        if (!only(a, known, "a component added", why, cap)) return 0;
        const char *ref = str_field(a, "ref"), *file = str_field(a, "file"), *from = str_field(a, "from");
        if (!ref || !ref_ok(ref)) return say(why, cap, "%s's \"add\": \"ref\" is the component's reference (LiftableRef)", what);
        if (!!mod_json_get(a, "file") == !!mod_json_get(a, "from"))
            return say(why, cap, "%s's \"add\" of %s has \"file\" (a component file of its pack) or \"from\" (an actor whose "
                       "component it copies), one of them", what, ref);
        if (mod_json_get(a, "file") && (!file || !file_ok(file) || !tail(file, ".bgyml")))
            return say(why, cap, "%s's \"add\" of %s: \"file\" is a .bgyml file of the pack (Component/...)", what, ref);
        if (mod_json_get(a, "from") && (!from || !game_name_ok(from)))
            return say(why, cap, "%s's \"add\" of %s: \"from\" is an actor's name", what, ref);
        if (!seen_once(&seen, ref, what, why, cap)) return 0;
    }
    if (rem && (rem->type != MOD_JSON_ARRAY || rem->count > 32)) return say(why, cap, "%s's \"remove\" is a list of at most 32 components", what);
    for (const ModJson *r = rem ? rem->child : NULL; r; r = r->next) {
        if (r->type != MOD_JSON_STRING || !ref_ok(r->str))
            return say(why, cap, "%s's \"remove\" holds components' references (LiftableRef)", what);
        if (!seen_once(&seen, r->str, what, why, cap)) return 0;
    }
    if (scripts && (scripts->type != MOD_JSON_ARRAY || scripts->count > 16)) return say(why, cap, "%s's \"scripts\" is a list of at most 16 names", what);
    for (const ModJson *s = scripts ? scripts->child : NULL; s; s = s->next) {
        if (s->type != MOD_JSON_STRING || !script_name_ok(s->str))
            return say(why, cap, "%s's \"scripts\" holds scripted components' names (\"mymod.Flee\": parts between '.')", what);
        for (const ModJson *t = scripts->child; t != s; t = t->next)
            if (!strcmp(t->str, s->str)) return say(why, cap, "%s's \"scripts\" names %s twice", what, s->str);
    }
    return 1;
}

/* a game texture's name: letters, digits, '_', '.' and '-', 1 to 127 bytes ("Mt_Body_Animal_Cucco_Alb"), not digits alone
   (the fake game's skin is a JavaScript object, whose keys of digits alone come first) */
static int texture_name_ok(const char *s) {
    const size_t n = s ? strlen(s) : 0;
    if (!n || n > 127 || strspn(s, "0123456789") == n) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_' ||
              s[i] == '.' || s[i] == '-'))
            return 0;
    return 1;
}
/* a skin's image: a .png file of the mod's (its value, or its "file"), and how it is encoded ("format") */
static const char *skin_file(const ModJson *v) { return v->type == MOD_JSON_STRING ? v->str : str_field(v, "file"); }
static const char *skin_format(const ModJson *v) {
    const char *f = v->type == MOD_JSON_OBJECT ? str_field(v, "format") : NULL;
    return f ? f : "auto";
}
/* an actor's "skin": an object of texture name: image, at most 32 (assets/modding/docs/assets.md); its model's project is
   <word>_<id>, which no model of the mod's may be named */
static int skin_ok(ModContent *c, const ModJson *d, const char *what, const char *id, char *why, size_t cap) {
    const ModJson *skin = mod_json_get(d, "skin");
    if (!skin) return 1;
    if (skin->type != MOD_JSON_OBJECT || !skin->count || skin->count > 32)
        return say(why, cap, "%s's \"skin\" is an object of 1 to 32 textures: { \"<texture name>\": \"<image>.png\" }", what);
    if (mod_json_get(d, "model")) return say(why, cap, "%s has a \"model\" or a \"skin\", not both", what);
    for (const ModJson *m = skin->child; m; m = m->next) {
        static const char *const known[] = {"file", "format", NULL};
        if (!texture_name_ok(m->key))
            return say(why, cap, "%s's skin: \"%.60s\" is no texture's name (letters, digits, _ . and -)", what, m->key);
        if (m->type == MOD_JSON_OBJECT && !only(m, known, "a skin's texture", why, cap)) return 0;
        const char *file = m->type == MOD_JSON_STRING || m->type == MOD_JSON_OBJECT ? skin_file(m) : NULL;
        if (!file || !file_ok(file) || !tail(file, ".png"))
            return say(why, cap, "%s's skin of %.60s is a .png file in the mod's folder, or { file, format }", what, m->key);
        const char *f = skin_format(m);
        if ((m->type == MOD_JSON_OBJECT && mod_json_get(m, "format") && !str_field(m, "format")) || (strcmp(f, "auto") && strcmp(f, "bc7") && strcmp(f, "rgba8")))
            return say(why, cap, "%s's skin of %.60s: \"format\" is \"auto\", \"bc7\" or \"rgba8\"", what, m->key);
        for (const ModJson *k = skin->child; k != m; k = k->next)
            if (!strcmp(k->key, m->key)) return say(why, cap, "%s's skin names %.60s twice", what, m->key);
    }
    char project[MOD_CONTENT_NAME];
    snprintf(project, sizeof project, "%s_%s", c->word, id);
    if (find_decl(c, K_MODEL, project)) return say(why, cap, "%s's skin would be the model %s, a model of this mod's: another id", what, project);
    return 1;
}

/* an actor's "animations": animation files of the mod's (.anim.bfres or .anim.bfres.zs, or { file, order }), at most 8,
   each served as Model/<word>_<id>_A<n>.anim.bfres.zs and put in its AnimationParam's AnimationResources, before the
   game's ("first", when left out) or after them ("last"): assets/modding/docs/assets.md#animations */
static const char *anim_file(const ModJson *v) { return v->type == MOD_JSON_STRING ? v->str : v->type == MOD_JSON_OBJECT ? str_field(v, "file") : NULL; }
static int anim_last(const ModJson *v) {
    const char *o = v->type == MOD_JSON_OBJECT ? str_field(v, "order") : NULL;
    return o && !strcmp(o, "last");
}
static int anims_ok(const ModJson *d, const char *what, char *why, size_t cap) {
    const ModJson *a = mod_json_get(d, "animations");
    if (!a) return 1;
    if (a->type != MOD_JSON_ARRAY || !a->count || a->count > 8) return say(why, cap, "%s's \"animations\" is a list of 1 to 8 animation files", what);
    for (const char *const *l = (const char *const[]){"params", "components", NULL}; *l; l++) {
        const ModJson *k = mod_json_get(d, *l);
        for (const ModJson *m = k && k->type == MOD_JSON_OBJECT ? k->child : NULL; m; m = m->next) {
            char stem[72];
            ref_stem(m->key, stem, sizeof stem);
            if (!strcmp(stem, "Animation"))
                return say(why, cap, "%s changes its Animation component and has \"animations\": the animations go into that component, so one of them", what);
        }
    }
    for (const ModJson *m = a->child; m; m = m->next) {
        static const char *const known[] = {"file", "order", NULL};
        if (m->type == MOD_JSON_OBJECT && !only(m, known, "an animation", why, cap)) return 0;
        const char *f = anim_file(m);
        if (!f || !file_ok(f) || !(tail(f, ".anim.bfres") || tail(f, ".anim.bfres.zs")))
            return say(why, cap, "%s's animations are .anim.bfres (or .anim.bfres.zs) files in the mod's folder, or { file, order }", what);
        const char *o = m->type == MOD_JSON_OBJECT ? str_field(m, "order") : NULL;
        if (m->type == MOD_JSON_OBJECT && mod_json_get(m, "order") && (!o || (strcmp(o, "first") && strcmp(o, "last"))))
            return say(why, cap, "%s's animation %.60s: \"order\" is \"first\" (before the game's) or \"last\"", what, leaf(f));
    }
    return 1;
}

static int actor_ok(ModContent *c, const ModJson *d, int item, char *name, char *why, size_t cap) {
    static const char *const known_actor[] = {"id", "from", "params", "rows", "model", "skin", "animations", "components", "add", "remove", "scripts", NULL};
    static const char *const known_item[] = {"id", "from", "params", "rows", "model", "skin", "animations", "components", "add", "remove", "scripts",
                                             "name", "description", "getMessage", "pouch", NULL};
    const char *what = item ? "an item" : "an actor";
    if (!only(d, item ? known_item : known_actor, what, why, cap)) return 0;
    const char *from = str_field(d, "from"), *id = str_field(d, "id"), *model = str_field(d, "model");
    if (!from || !game_name_ok(from)) return say(why, cap, "%s's \"from\" names the actor it copies (letters, digits and _)", what);
    if (mod_json_get(d, "model") && (!model || !find_decl(c, K_MODEL, model)))
        return say(why, cap, "%s's \"model\" is a model's name that content.model gave, declared before it", what);
    /* its category: what it copies' first part */
    char cat[MOD_CONTENT_NAME];
    const char *us = strchr(from, '_');
    if (us && us > from) snprintf(cat, sizeof cat, "%.*s", (int)(us - from), from);
    else snprintf(cat, sizeof cat, "Mod");
    if (strlen(cat) + 1 + 9 + 1 + strlen(id) >= MOD_CONTENT_NAME)
        return say(why, cap, "%s's name would be over 63 bytes: a shorter id (the actor it copies starts \"%s_\")", what, cat);
    if (snprintf(name, MOD_CONTENT_NAME, "%s_%s_%s", cat, c->word, id) >= MOD_CONTENT_NAME) return say(why, cap, "%s's name is too long", what);
    const ModJson *rows = mod_json_get(d, "rows");
    if (!kit_ok(d, what, why, cap) || !skin_ok(c, d, what, id, why, cap) || !anims_ok(d, what, why, cap)) return 0;
    if (rows && rows->type != MOD_JSON_OBJECT) return say(why, cap, "%s's \"rows\" is an object of tables", what);
    for (const ModJson *m = rows ? rows->child : NULL; m; m = m->next) {
        int known = 0;
        for (int t = 0; t < 3; t++) known |= !strcmp(m->key, tables[t]);
        if (!known || (!item && !strcmp(m->key, "PouchActorInfo")))
            return say(why, cap, "%s's rows: \"%.40s\" is not ActorInfo or GameActorInfo%s", what, m->key, item ? " or PouchActorInfo" : "");
        char w[80];
        snprintf(w, sizeof w, "%s's rows.%.40s", what, m->key);
        if (!paths_ok(m, w, why, cap)) return 0;
    }
    if (item) {
        if (!localized_ok(mod_json_get(d, "name"), "an item's name", why, cap) ||
            !localized_ok(mod_json_get(d, "description"), "an item's description", why, cap) ||
            !localized_ok(mod_json_get(d, "getMessage"), "an item's getMessage", why, cap) ||
            !paths_ok(mod_json_get(d, "pouch"), "an item's pouch", why, cap))
            return 0;
        if (mod_json_get(rows, "PouchActorInfo") && mod_json_get(d, "pouch"))
            return say(why, cap, "an item's pouch row is \"pouch\" or rows.PouchActorInfo, not both");
    }
    return 1;
}

static int file_ok(const char *f) {   /* a path inside the mod's folder: parts between '/', none empty, "." or "..", no '\\' or ':' */
    if (!f || !*f || *f == '/' || strlen(f) > 400) return 0;
    for (const char *p = f; *p;) {
        const size_t n = strcspn(p, "/");
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        for (size_t i = 0; i < n; i++)
            if ((unsigned char)p[i] < 0x20 || p[i] == '\\' || p[i] == ':' || p[i] == '"') return 0;
        p += n;
        if (*p == '/' && !*++p) return 0;
    }
    return 1;
}
static int tail(const char *s, const char *t) {
    const size_t n = strlen(s), k = strlen(t);
    return n >= k && !strcmp(s + n - k, t);
}
static const char *leaf(const char *p) { return strrchr(p, '/') ? strrchr(p, '/') + 1 : p; }

/* a model's texture: its file (a string, or { file, format, srgb }) */
static const char *model_texture_file(const ModJson *t) {
    return t->type == MOD_JSON_STRING ? t->str : t->type == MOD_JSON_OBJECT ? str_field(t, "file") : NULL;
}
/* the texture a model's texture file is: its file name without .bntx.zs or .png */
static void texture_name_of(const char *f, char *out, size_t cap) {
    const char *l = leaf(f);
    const size_t n = strlen(l), cut = tail(l, ".bntx.zs") ? 8 : tail(l, ".png") ? 4 : 0;
    snprintf(out, cap, "%.*s", (int)(n - cut), l);
}
/* how a model's PNG texture is made (the output's "from": "bntx:<format>:<file>", host/modapi/content.c): bc7 or rgba8,
   sRGB (colour, the default) or unorm */
static void model_png_from(const ModJson *t, char *out, size_t cap) {
    const char *f = t->type == MOD_JSON_OBJECT ? str_field(t, "format") : NULL;
    const ModJson *srgb = t->type == MOD_JSON_OBJECT ? mod_json_get(t, "srgb") : NULL;
    snprintf(out, cap, "bntx:%s-%s:%s", f ? f : "bc7", srgb && srgb->type == MOD_JSON_FALSE ? "unorm" : "srgb", model_texture_file(t));
}

static int model_ok(ModContent *c, const ModJson *d, char *name, char *why, size_t cap) {
    static const char *const known[] = {"id", "file", "textures", NULL};
    if (!only(d, known, "a model", why, cap)) return 0;
    const char *file = str_field(d, "file");
    if (!file_ok(file) || !tail(file, ".bfres.zs"))
        return say(why, cap, "a model's \"file\" is its .bfres.zs file in the mod's folder (\"models/x.bfres.zs\")");
    const ModJson *tex = mod_json_get(d, "textures");
    if (tex && (tex->type != MOD_JSON_ARRAY || tex->count > 64)) return say(why, cap, "a model's \"textures\" is a list of at most 64 files");
    for (const ModJson *t = tex ? tex->child : NULL; t; t = t->next) {
        static const char *const known_png[] = {"file", "format", "srgb", NULL};
        const char *f = model_texture_file(t);
        const int png = f && tail(f, ".png");
        if (t->type == MOD_JSON_OBJECT && !only(t, known_png, "a model's texture", why, cap)) return 0;
        if (!f || !file_ok(f) || !(png || (t->type == MOD_JSON_STRING && tail(f, ".bntx.zs"))))
            return say(why, cap, "a model's textures are .bntx.zs files in the mod's folder, or .png images (\"x.png\" or { file, "
                       "format, srgb })");
        if (strncmp(leaf(f), c->word, 9) || leaf(f)[9] != '_')
            return say(why, cap, "a model's texture file is named %s_<name>%s, so it is no game texture and no other "
                       "mod's (\"%.60s\")", c->word, png ? ".png" : ".bntx.zs", leaf(f));
        const ModJson *fmt = t->type == MOD_JSON_OBJECT ? mod_json_get(t, "format") : NULL, *srgb = t->type == MOD_JSON_OBJECT ? mod_json_get(t, "srgb") : NULL;
        if (fmt && (fmt->type != MOD_JSON_STRING || (strcmp(fmt->str, "bc7") && strcmp(fmt->str, "rgba8"))))
            return say(why, cap, "a model's texture %.60s: \"format\" is \"bc7\" or \"rgba8\"", leaf(f));
        if (srgb && srgb->type != MOD_JSON_TRUE && srgb->type != MOD_JSON_FALSE)
            return say(why, cap, "a model's texture %.60s: \"srgb\" is true (colour) or false (data: normals, masks)", leaf(f));
        char a[300], b[300];
        texture_name_of(f, a, sizeof a);
        for (const ModJson *u = tex->child; u != t; u = u->next)
            if (model_texture_file(u) && (texture_name_of(model_texture_file(u), b, sizeof b), !strcmp(a, b)))
                return say(why, cap, "a model names the texture %.60s twice", a);
    }
    snprintf(name, MOD_CONTENT_NAME, "%s_%s", c->word, str_field(d, "id"));
    for (int i = 0; i < c->n; i++)
        if (c->v[i].kind <= K_ACTOR && mod_json_get(c->v[i].json, "skin") && !strcmp(c->v[i].id, str_field(d, "id")))
            return say(why, cap, "a model's name %s is the skin of this mod's %s %s already: another id", name, kinds[c->v[i].kind], c->v[i].id);
    return 1;
}

static int number_list(const ModJson *v, int n) {
    if (!v || v->type != MOD_JSON_ARRAY || v->count != n) return 0;
    for (const ModJson *m = v->child; m; m = m->next)
        if (m->type != MOD_JSON_NUMBER || m->num > 1e7 || m->num < -1e7) return 0;
    return 1;
}

static int place_ok(ModContent *c, const ModJson *d, char *name, char *why, size_t cap) {
    static const char *const known[] = {"id", "map", "actor", "position", "rotation", "scale", "params", "age", "layer", NULL};
    if (!only(d, known, "a placement", why, cap)) return 0;
    const char *map = str_field(d, "map"), *actor = str_field(d, "actor"), *age = str_field(d, "age"), *layer = str_field(d, "layer");
    if (!map || !game_name_ok(map)) return say(why, cap, "a placement's \"map\" is a map's name (KokiriForest)");
    if (!actor || !game_name_ok(actor)) return say(why, cap, "a placement's \"actor\" is an actor's game name");
    if (strstr(actor, "_M") && !find_decl(c, -1, actor)) {
        char w[10];
        const char *at = strstr(actor, "_M");
        memcpy(w, at + 1, 9), w[9] = 0;
        int hex = strlen(at) >= 11 && at[10] == '_';
        for (int k = 1; hex && k < 9; k++) hex = (w[k] >= '0' && w[k] <= '9') || (w[k] >= 'a' && w[k] <= 'f');
        if (hex && strcmp(w, c->word))
            return say(why, cap, "a placement's actor \"%.63s\" is another mod's: a mod places its own and the game's", actor);
    }
    if (!number_list(mod_json_get(d, "position"), 3)) return say(why, cap, "a placement's \"position\" is [x, y, z]");
    if (mod_json_get(d, "rotation") && !number_list(mod_json_get(d, "rotation"), 3)) return say(why, cap, "a placement's \"rotation\" is [x, y, z] in degrees");
    if (mod_json_get(d, "scale") && !number_list(mod_json_get(d, "scale"), 3)) return say(why, cap, "a placement's \"scale\" is [x, y, z]");
    const ModJson *params = mod_json_get(d, "params");
    if (params && params->type != MOD_JSON_OBJECT) return say(why, cap, "a placement's \"params\" is an object (its Dynamic)");
    if (mod_json_get(d, "age") && (!age || (strcmp(age, "child") && strcmp(age, "adult") && strcmp(age, "both"))))
        return say(why, cap, "a placement's \"age\" is \"child\", \"adult\" or \"both\"");
    if (mod_json_get(d, "layer") && (!layer || (strcmp(layer, "dynamic") && strcmp(layer, "static"))))
        return say(why, cap, "a placement's \"layer\" is \"dynamic\" or \"static\"");
    char file[200];
    snprintf(file, sizeof file, "Banc/%s/%s_%s_%s.bcett.byml.zs", map, map, age && !strcmp(age, "adult") ? "Adult" : "Child",
             layer && !strcmp(layer, "static") ? "Static" : "Dynamic");
    snprintf(name, MOD_CONTENT_NAME, "0x%016llx", (unsigned long long)mod_content_place_hash(c->mod, file, str_field(d, "id")));
    return 1;
}

/* a placement's id as items.checked and content.read.placements give it: 16 hex digits, "0x" before them or not; 0 when not */
static uint64_t placement_id(const char *s) {
    if (!s) return 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (strlen(s) != 16) return 0;
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        const char ch = s[i];
        const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint64_t)d;
    }
    return v;
}

/* a map's file of placements as the host's reader names it: Banc/<folder>/<map>_Dynamic.bcett.byml.zs or _Static */
static int change_file_ok(const char *f) {
    if (!f || strncmp(f, "Banc/", 5)) return 0;
    const char *slash = strchr(f + 5, '/');
    if (!slash || slash == f + 5 || slash - (f + 5) > 63 || strchr(slash + 1, '/')) return 0;
    for (const char *p = f + 5; p < slash; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
    const char *base = slash + 1;
    const size_t n = strlen(base);
    static const char *const ends[] = {"_Dynamic.bcett.byml.zs", "_Static.bcett.byml.zs"};
    for (int e = 0; e < 2; e++) {
        const size_t el = strlen(ends[e]);
        if (n <= el || n - el > 63 || strcmp(base + n - el, ends[e])) continue;
        for (size_t i = 0; i < n - el; i++) {
            const char ch = base[i];
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return 0;
        }
        return 1;
    }
    return 0;
}

/* a change of one of the game's placements: its actor (Gyaml) and some of its parameters (Dynamic), keys it has */
static int change_ok(const ModJson *d, char *name, char *why, size_t cap) {
    static const char *const known[] = {"file", "placement", "actor", "params", NULL};
    if (!only(d, known, "a change", why, cap)) return 0;
    const char *actor = str_field(d, "actor");
    if (!change_file_ok(str_field(d, "file")))
        return say(why, cap, "a change's \"file\" is the placement's map file, as read.placements gives it "
                   "(Banc/<folder>/<map>_Dynamic.bcett.byml.zs or _Static)");
    const uint64_t id = placement_id(str_field(d, "placement"));
    if (!id) return say(why, cap, "a change's \"placement\" is the placement's id: 16 hex digits (as content.read.placements gives it)");
    if (mod_json_get(d, "actor") && (!actor || !game_name_ok(actor))) return say(why, cap, "a change's \"actor\" is an actor's game name");
    const ModJson *params = mod_json_get(d, "params");
    if (params && params->type != MOD_JSON_OBJECT) return say(why, cap, "a change's \"params\" is an object (keys of its Dynamic)");
    for (const ModJson *m = params ? params->child : NULL; m; m = m->next) {
        if (!game_name_ok(m->key)) return say(why, cap, "a change's params are keys of letters, digits and _ (\"%.40s\" is not)", m->key ? m->key : "");
        if (m->type != MOD_JSON_STRING && m->type != MOD_JSON_NUMBER && m->type != MOD_JSON_TRUE && m->type != MOD_JSON_FALSE)
            return say(why, cap, "a change's param \"%.40s\" is a string, a number or a boolean", m->key);
    }
    if (!actor && !(params && params->count)) return say(why, cap, "a change changes something: \"actor\", \"params\" or both");
    snprintf(name, MOD_CONTENT_NAME, "0x%016llx", (unsigned long long)id);
    return 1;
}

/* a tree's source: "AI/<name>.<kind>.ainb", a behaviour tree of the pack of the actor that uses it (mod_content_tree_rest:
   its "<kind>", as "action.root") */
static const char *tree_rest(const char *from) {
    if (!from || strncmp(from, "AI/", 3) || strchr(from + 3, '/') || !tail(from, ".ainb") || !file_ok(from)) return NULL;
    const char *dot = strchr(from + 3, '.');
    return dot && dot > from + 3 && dot < from + strlen(from) - 5 ? dot + 1 : NULL;
}
static int number_or(const ModJson *v) {
    return v && (v->type == MOD_JSON_NUMBER || v->type == MOD_JSON_STRING || v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE);
}
/* a tree's node: its index (a whole number), its name or a new node's id (a string), or {"command": its index or name} */
static int node_ref_ok(const ModJson *v) {
    if (v && v->type == MOD_JSON_OBJECT) {
        const ModJson *c = mod_json_get(v, "command");
        return v->count == 1 && c && ((c->type == MOD_JSON_NUMBER && c->num >= 0 && c->num < 4096 && c->num == (double)(long)c->num) ||
                                      (c->type == MOD_JSON_STRING && *c->str && strlen(c->str) < 128));
    }
    return v && ((v->type == MOD_JSON_NUMBER && v->num >= 0 && v->num < 65536 && v->num == (double)(long)v->num) ||
                 (v->type == MOD_JSON_STRING && *v->str && strlen(v->str) < 128));
}
static int value_ok(const ModJson *v) {   /* a number, a bool, a string or [x, y, z] */
    if (number_or(v)) return 1;
    if (!v || v->type != MOD_JSON_ARRAY || v->count != 3) return 0;
    for (const ModJson *e = v->child; e; e = e->next)
        if (e->type != MOD_JSON_NUMBER) return 0;
    return 1;
}
/* one of a tree's new nodes (its add[i]): its fields' shapes (what they name is checked against the player's game's
   schema when the pack is made: host/mod_ainb_add.h) */
static int add_ok(const ModJson *d, int i, char ids[][MOD_CONTENT_ID + 1], char *why, size_t cap) {
    static const char *const known[] = {"id", "kind", "class", "params", "inputs", "children", "cases", "default", "weights", NULL};
    static const char *const kinds_[] = {"sequence", "simultaneous", "selector.bool", "selector.int", "selector.random"};
    char w[64];
    snprintf(w, sizeof w, "a tree's add[%d]", i);
    if (d->type != MOD_JSON_OBJECT) return say(why, cap, "%s is a new node: { id, kind or class, ... }", w);
    if (!only(d, known, w, why, cap)) return 0;
    const char *id = str_field(d, "id"), *kind = str_field(d, "kind"), *cls = str_field(d, "class");
    if (!mod_content_id_ok(id)) return say(why, cap, "%s has \"id\": a letter, then letters and digits, at most %d", w, MOD_CONTENT_ID);
    for (int q = 0; q < i; q++)
        if (!strcmp(ids[q], id)) return say(why, cap, "%s: the id %s is there twice", w, id);
    snprintf(ids[i], MOD_CONTENT_ID + 1, "%s", id);
    int k = -1;
    for (int q = 0; kind && q < 5; q++)
        if (!strcmp(kind, kinds_[q])) k = q;
    if (!!mod_json_get(d, "kind") == !!mod_json_get(d, "class") || (mod_json_get(d, "kind") && k < 0) ||
        (mod_json_get(d, "class") && (!cls || !*cls || strlen(cls) > 127)))
        return say(why, cap, "%s has a \"kind\" (sequence, simultaneous, selector.bool, selector.int, selector.random) or a "
                   "\"class\" (one of the game's), not both", w);
    for (int pk = 0; pk < 2; pk++) {
        const ModJson *o = mod_json_get(d, pk ? "inputs" : "params");
        if (!o) continue;
        if (o->type != MOD_JSON_OBJECT || o->count > 64) return say(why, cap, "%s's \"%s\" is an object of at most 64 names and values", w, pk ? "inputs" : "params");
        for (const ModJson *v = o->child; v; v = v->next)
            if (!*v->key || strlen(v->key) > 127 || !value_ok(v))
                return say(why, cap, "%s's %s %.40s is a number, a bool, a string or [x, y, z]", w, pk ? "input" : "parameter", v->key);
    }
    const ModJson *ch = mod_json_get(d, "children"), *cases = mod_json_get(d, "cases"), *def = mod_json_get(d, "default"),
                  *weights = mod_json_get(d, "weights");
    if ((cases || def) && k != 3) return say(why, cap, "%s: \"cases\" and \"default\" are a selector.int's", w);
    if (weights && k != 4) return say(why, cap, "%s: \"weights\" are a selector.random's", w);
    if (k == 0 || k == 1 || k == 4) {
        if (!ch || ch->type != MOD_JSON_ARRAY || ch->count < 1 || ch->count > 255) return say(why, cap, "%s's \"children\" is a list of 1 to 255 nodes", w);
        for (const ModJson *e = ch->child; e; e = e->next)
            if (!node_ref_ok(e)) return say(why, cap, "%s's children are nodes: an index, a name or id, or {\"command\": n}", w);
        if (weights && (weights->type != MOD_JSON_ARRAY || weights->count != ch->count))
            return say(why, cap, "%s's \"weights\" are one number above 0 a child", w);
        for (const ModJson *e = weights ? weights->child : NULL; e; e = e->next)
            if (e->type != MOD_JSON_NUMBER || !(e->num > 0) || e->num > 3.4e38) return say(why, cap, "%s's \"weights\" are one number above 0 a child", w);
    } else if (k == 2) {
        if (!ch || ch->type != MOD_JSON_OBJECT || ch->count != 2 || !node_ref_ok(mod_json_get(ch, "true")) || !node_ref_ok(mod_json_get(ch, "false")))
            return say(why, cap, "%s's \"children\" is { true: <node>, false: <node> }", w);
    } else if (k == 3) {
        if (ch) return say(why, cap, "%s: a selector.int's children are its \"cases\" and \"default\"", w);
        if (!cases || cases->type != MOD_JSON_ARRAY || cases->count < 1 || cases->count > 254 || !node_ref_ok(def))
            return say(why, cap, "%s has \"cases\" (1 to 254 of { is, child }) and \"default\": a node", w);
        for (const ModJson *e = cases->child; e; e = e->next) {
            const ModJson *is = e->type == MOD_JSON_OBJECT ? mod_json_get(e, "is") : NULL;
            if (!is || e->count != 2 || is->type != MOD_JSON_NUMBER || is->num != (double)(int32_t)is->num || !node_ref_ok(mod_json_get(e, "child")))
                return say(why, cap, "%s's cases are { is: <a whole number>, child: <node> }", w);
        }
    } else if (ch) {
        if (ch->type != MOD_JSON_OBJECT || ch->count > 16) return say(why, cap, "%s's \"children\" is an object of its class's slots and nodes", w);
        for (const ModJson *e = ch->child; e; e = e->next)
            if (!node_ref_ok(e)) return say(why, cap, "%s's children are nodes: an index, a name or id, or {\"command\": n}", w);
    }
    return 1;
}
static int tree_ok(ModContent *c, const ModJson *d, char *name, char *why, size_t cap) {
    static const char *const known[] = {"id", "from", "add", "patch", NULL};
    if (!only(d, known, "a tree", why, cap)) return 0;
    const char *from = str_field(d, "from"), *rest = tree_rest(from);
    if (!rest) return say(why, cap, "a tree's \"from\" is a behaviour tree of the pack: \"AI/<name>.<kind>.ainb\"");
    const ModJson *patch = mod_json_get(d, "patch"), *add = mod_json_get(d, "add");
    if (patch && (patch->type != MOD_JSON_ARRAY || patch->count > 256)) return say(why, cap, "a tree's \"patch\" is a list of at most 256 changes");
    if (add && (add->type != MOD_JSON_ARRAY || add->count > MOD_AINB_ADD_MAX))
        return say(why, cap, "a tree's \"add\" is a list of at most %d new nodes", MOD_AINB_ADD_MAX);
    {
        char (*ids)[MOD_CONTENT_ID + 1] = add && add->count ? (char(*)[MOD_CONTENT_ID + 1])calloc((size_t)add->count, sizeof *ids) : NULL;
        if (add && add->count && !ids) return say(why, cap, "out of memory");
        int i = 0, ok = 1;
        for (const ModJson *o = add ? add->child : NULL; ok && o; o = o->next, i++) ok = add_ok(o, i, ids, why, cap);
        free(ids);
        if (!ok) return 0;
    }
    int i = 0;
    for (const ModJson *o = patch ? patch->child : NULL; o; o = o->next, i++) {
        const char *op = o->type == MOD_JSON_OBJECT ? str_field(o, "op") : NULL;
        static const char *const k_param[] = {"op", "node", "name", "value", NULL}, *const k_bb[] = {"op", "name", "value", NULL},
                                 *const k_link[] = {"op", "node", "link", "to", NULL}, *const k_root[] = {"op", "command", "to", NULL};
        const char *const *known_op = !op ? NULL : !strcmp(op, "param") || !strcmp(op, "input") ? k_param
                                      : !strcmp(op, "blackboard") ? k_bb : !strcmp(op, "link") ? k_link
                                      : !strcmp(op, "root") ? k_root : NULL;
        if (!known_op) return say(why, cap, "a tree's patch[%d] has \"op\" \"param\", \"input\", \"blackboard\", \"link\" or \"root\"", i);
        char w[64];
        snprintf(w, sizeof w, "a tree's patch[%d]", i);
        if (!only(o, known_op, w, why, cap)) return 0;
        const char *pname = str_field(o, "name");
        if ((known_op == k_param || known_op == k_bb) && (!pname || !*pname || strlen(pname) > 127))
            return say(why, cap, "a tree's patch[%d] has \"name\", the parameter's name", i);
        if ((known_op == k_param || known_op == k_link) && !node_ref_ok(mod_json_get(o, "node")))
            return say(why, cap, "a tree's patch[%d] has \"node\": the node's index, or its name", i);
        if ((known_op == k_param || known_op == k_bb) && !value_ok(mod_json_get(o, "value")))
            return say(why, cap, "a tree's patch[%d] has \"value\": a number, a bool, a string or [x, y, z]", i);
        if (known_op == k_link) {
            const ModJson *l = mod_json_get(o, "link");
            if (!l || l->type != MOD_JSON_NUMBER || l->num < 0 || l->num > 255 || l->num != (double)(long)l->num)
                return say(why, cap, "a tree's patch[%d] has \"link\": which of the node's links (0, 1...)", i);
        }
        if (known_op == k_root) {
            const ModJson *cm = mod_json_get(o, "command");
            if (!cm || !((cm->type == MOD_JSON_NUMBER && cm->num >= 0 && cm->num < 4096 && cm->num == (double)(long)cm->num) ||
                         (cm->type == MOD_JSON_STRING && *cm->str && strlen(cm->str) < 128)))
                return say(why, cap, "a tree's patch[%d] has \"command\": the command's index, or its name", i);
        }
        if ((known_op == k_link || known_op == k_root) && !node_ref_ok(mod_json_get(o, "to")))
            return say(why, cap, "a tree's patch[%d] has \"to\": the node it leads to", i);
    }
    const size_t rl = strlen(rest) - 5;   /* (".ainb" left out) */
    if (snprintf(name, MOD_CONTENT_NAME, "%s_%s.%.*s", c->word, str_field(d, "id"), (int)rl, rest) >= MOD_CONTENT_NAME)
        return say(why, cap, "a tree's name would be over 63 bytes: a shorter id");
    return 1;
}

static int text_ok(const ModJson *d, char *name, char *why, size_t cap) {
    static const char *const known[] = {"file", "label", "text", NULL};
    if (!only(d, known, "a text", why, cap)) return 0;
    const char *file = str_field(d, "file"), *label = str_field(d, "label");
    if (!file || !file_ok(file) || !tail(file, ".msbt")) return say(why, cap, "a text's \"file\" is a message file in the archives (ActorMsg/PouchContent.msbt)");
    if (!label || !*label || strlen(label) > 255) return say(why, cap, "a text's \"label\" is 1 to 255 bytes");
    for (const char *p = label; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == '"' || *p == '\\') return say(why, cap, "a text's label holds a character a label does not");
    if (!mod_json_get(d, "text")) return say(why, cap, "a text has \"text\"");
    if (!localized_ok(mod_json_get(d, "text"), "a text's text", why, cap)) return 0;
    snprintf(name, MOD_CONTENT_NAME, "%.63s", label);
    return 1;
}

/* (mod_patch.h: declared here, as that header names its own ModJson, not mod_json.h's) */
int mod_patch_check(const char *text, size_t n, char *why, size_t cap);
/* a flag: its op of a flags patch (mod_patch.h "flags"), read by mod_patch_check, so the stage and the patch have one rule */
static void flag_op(Buf *b, const Decl *e, const ModJson *d, const char *name);
static int flag_ok(ModContent *c, const ModJson *d, const char *def, char *name, char *why, size_t cap) {
    static const char *const known[] = {"id", "kind", "default", "values", "reset", "bind", NULL};
    if (!only(d, known, "a flag", why, cap)) return 0;
    /* (bind: what Longshot keeps it set to, host/modapi/content.c modrt_content_binds; not part of the flag list's op) */
    const ModJson *bind = mod_json_get(d, "bind");
    if (bind) {
        const char *b = str_field(d, "bind"), *kind = str_field(d, "kind");
        if (!b || strcmp(b, MOD_CONTENT_BIND_SUNG)) return say(why, cap, "a flag's \"bind\" is \"%s\"", MOD_CONTENT_BIND_SUNG);
        if (!kind || strcmp(kind, "bool")) return say(why, cap, "a flag with \"bind\" is a bool");
    }
    snprintf(name, MOD_CONTENT_NAME, "%s.%s", c->word, str_field(d, "id"));
    const Decl e = {K_FLAG, "", "", (char *)def, 0, NULL};
    Buf b = {0};
    puts_(&b, "{\"target\": \"x\", \"flags\": [");
    flag_op(&b, &e, d, name);
    puts_(&b, "]}");
    char pwhy[200];
    const int ok = !b.bad && mod_patch_check(b.p, b.n, pwhy, sizeof pwhy);
    free(b.p);
    if (!ok) return say(why, cap, "a flag: %s", b.bad ? "out of memory" : strncmp(pwhy, "op 1: ", 6) ? pwhy : pwhy + 6);
    return 1;
}

int mod_content_declare(ModContent *c, const char *kind, const char *def, size_t len, char *out, size_t cap, char *why,
                        size_t why_cap) {
    if (why && why_cap) why[0] = 0;
    int k = -1;
    for (int i = 0; i < K_COUNT && k < 0; i++)
        if (!strcmp(kind, kinds[i])) k = i;
    if (k < 0) return say(why, why_cap, "\"%.20s\" is not a kind of content", kind);
    if (c->n >= MOD_CONTENT_DECLS) return say(why, why_cap, "a mod declares at most %d things", MOD_CONTENT_DECLS);
    if (len > MOD_CONTENT_DEF_MAX) return say(why, why_cap, "a declaration is at most %d bytes as JSON", MOD_CONTENT_DEF_MAX);
    char jwhy[200];
    ModJson *d = mod_json_parse(def, len, jwhy, sizeof jwhy);
    if (!d) return say(why, why_cap, "not JSON: %s", jwhy);
    char name[MOD_CONTENT_NAME] = "";
    const char *id = str_field(d, "id");
    int ok = d->type == MOD_JSON_OBJECT ? 1 : say(why, why_cap, "a declaration is an object");
    if (ok && !NO_ID(k) && (!id || !mod_content_id_ok(id)))
        ok = say(why, why_cap, "\"id\" is the mod's own name for it: a letter, then letters and digits, at most %d", MOD_CONTENT_ID);
    for (int i = 0; ok && !NO_ID(k) && i < c->n; i++)   /* (items and actors share their names; models and places their own) */
        if (!NO_ID(c->v[i].kind) && !strcmp(c->v[i].id, id) &&
            ((c->v[i].kind <= K_ACTOR && k <= K_ACTOR) || c->v[i].kind == k))
            ok = say(why, why_cap, "the id \"%s\" is this mod's %s already", id, kinds[c->v[i].kind]);
    if (ok) {
        switch (k) {
        case K_ITEM: ok = actor_ok(c, d, 1, name, why, why_cap); break;
        case K_ACTOR: ok = actor_ok(c, d, 0, name, why, why_cap); break;
        case K_MODEL: ok = model_ok(c, d, name, why, why_cap); break;
        case K_PLACE: ok = place_ok(c, d, name, why, why_cap); break;
        case K_FLAG: ok = flag_ok(c, d, def, name, why, why_cap); break;
        case K_TREE: ok = tree_ok(c, d, name, why, why_cap); break;
        case K_CHANGE: ok = change_ok(d, name, why, why_cap); break;
        default: ok = text_ok(d, name, why, why_cap); break;
        }
    }
    if (ok && c->n == c->cap) {
        const int ncap = c->cap ? c->cap * 2 : 16;
        Decl *g = (Decl *)realloc(c->v, sizeof *g * (size_t)ncap);
        if (!g) ok = say(why, why_cap, "out of memory");
        else c->v = g, c->cap = ncap;
    }
    char *copy = ok ? (char *)malloc(len + 1) : NULL;
    if (ok && !copy) ok = say(why, why_cap, "out of memory");
    if (!ok) {
        mod_json_free(d);
        return 0;
    }
    memcpy(copy, def, len), copy[len] = 0;
    Decl *e = &c->v[c->n++];
    memset(e, 0, sizeof *e);
    e->kind = k, e->def = copy, e->len = len, e->json = d;
    snprintf(e->id, sizeof e->id, "%s", NO_ID(k) ? "" : id);
    snprintf(e->name, sizeof e->name, "%s", name);
    if (out && cap) snprintf(out, cap, "%s", name);
    return 1;
}

static void put_raw(Buf *b, const Decl *e, const ModJson *v) { put(b, e->def + v->start, v->end - v->start); }

/* a flag's op of the flags patch: its name, kind and the declaration's default, values and reset as written */
static void flag_op(Buf *b, const Decl *e, const ModJson *d, const char *name) {
    puts_(b, "{\"op\": \"add\", \"name\": ");
    put_str(b, name);
    puts_(b, ", \"kind\": ");
    const ModJson *kind = mod_json_get(d, "kind");
    if (kind) put_raw(b, e, kind);
    else puts_(b, "null");
    static const char *const more[] = {"default", "values", "reset"};
    for (int i = 0; i < 3; i++) {
        const ModJson *v = mod_json_get(d, more[i]);
        if (v) putf(b, ", \"%s\": ", more[i]), put_raw(b, e, v);
    }
    puts_(b, "}");
}

char *mod_content_plan(const ModContent *c, size_t *len) {
    Buf b = {0};
    puts_(&b, "{\"content\": 1, \"mod\": ");
    put_str(&b, c->mod);
    puts_(&b, ", \"decls\": [");
    for (int i = 0; i < c->n; i++) {
        putf(&b, "%s\n  {\"kind\": \"%s\", \"def\": ", i ? "," : "", kinds[c->v[i].kind]);
        put(&b, c->v[i].def, c->v[i].len);
        puts_(&b, "}");
    }
    puts_(&b, "\n]}\n");
    if (b.bad) {
        free(b.p);
        return NULL;
    }
    if (len) *len = b.n;
    return b.p;
}

ModContent *mod_content_from_plan(const char *mod_id, const char *default_language, const char *text, size_t len, char *why,
                                  size_t why_cap) {
    char jwhy[200];
    ModJson *root = mod_json_parse_members(text, len, MOD_CONTENT_DECLS + 8, jwhy, sizeof jwhy);
    if (!root) return say(why, why_cap, "the plan is not JSON: %s", jwhy), NULL;
    const ModJson *v = mod_json_get(root, "content"), *mod = mod_json_get(root, "mod"), *decls = mod_json_get(root, "decls");
    ModContent *c = NULL;
    if (!v || v->type != MOD_JSON_NUMBER || v->num != 1 || !mod || mod->type != MOD_JSON_STRING || strcmp(mod->str, mod_id) ||
        !decls || decls->type != MOD_JSON_ARRAY)
        say(why, why_cap, "not a plan of this mod's");
    else if ((c = mod_content_new(mod_id, default_language)) != NULL)
        for (const ModJson *d = decls->child; d; d = d->next) {
            const char *kind = str_field(d, "kind");
            const ModJson *def = mod_json_get(d, "def");
            char out[MOD_CONTENT_NAME], w[256];
            if (!kind || !def || !mod_content_declare(c, kind, text + def->start, def->end - def->start, out, sizeof out, w, sizeof w)) {
                say(why, why_cap, "the plan's declaration %d: %s", mod_content_count(c) + 1, kind && def ? w : "not one");
                mod_content_free(c);
                c = NULL;
                break;
            }
        }
    mod_json_free(root);
    return c;
}

/* ---- the outputs */
/* a language code's language: "USen" en, "CNzh" zh-Hans, "TWzh" zh-Hant, another as it is */
static void lang_of(const char *code, char *out, size_t cap) {
    if (!strcmp(code, "CNzh")) snprintf(out, cap, "zh-Hans");
    else if (!strcmp(code, "TWzh")) snprintf(out, cap, "zh-Hant");
    else if (strlen(code) == 4) snprintf(out, cap, "%s", code + 2);
    else if (snprintf(out, cap, "%s", code) >= (int)cap) out[0] = 0;
}
/* the keys a localized text may have for an archive ("Mals/USen.Product.110.sarc.zs"), best first: its code, its
   language, the manifest's defaultLanguage ("USen") and its language, English */
enum { LANG_KEYS = 5 };
static void lang_keys(const char *archive, const char *dflt, char keys[LANG_KEYS][24]) {
    const char *l = leaf(archive);
    snprintf(keys[0], 24, "%.*s", (int)(strcspn(l, ".") < 23 ? strcspn(l, ".") : 23), l);   /* USen */
    lang_of(keys[0], keys[1], 24);
    if (snprintf(keys[2], 24, "%s", dflt ? dflt : "") >= 24) keys[2][0] = 0;
    lang_of(keys[2], keys[3], 24);
    snprintf(keys[4], 24, "en");
}
/* the text of a localized value for an archive: NULL none (an object without any of its keys: its first text) */
static const char *text_for(const ModJson *v, const char *archive, const char *dflt) {
    if (!v) return NULL;
    if (v->type == MOD_JSON_STRING) return v->str;
    char keys[LANG_KEYS][24];
    lang_keys(archive, dflt, keys);
    for (int k = 0; k < LANG_KEYS; k++) {
        const char *s = keys[k][0] ? str_field(v, keys[k]) : NULL;
        if (s) return s;
    }
    return v->child && v->child->type == MOD_JSON_STRING ? v->child->str : NULL;
}

typedef struct { ModContentPut *put; void *ctx; int stopped; } Out;
static int emit(Out *o, const char *rel, Buf *b) {
    if (o->stopped || b->bad) return 0;
    if (!o->put(rel, (const uint8_t *)b->p, b->n, NULL, o->ctx)) return o->stopped = 1, 0;
    return 1;
}

/* the actor table's rows patch: each actor and item copying its row (and, of its overrides, the table's) */
static int rows_patch(const ModContent *c, const char *target, const char *table, Out *o) {
    Buf b = {0};
    int any = 0;
    puts_(&b, "{\"description\": \"the content stage: new actors' rows\", \"target\": ");
    put_str(&b, target);
    puts_(&b, ", \"rows\": [");
    for (int i = 0; i < c->n; i++) {
        const Decl *e = &c->v[i];
        if (e->kind > K_ACTOR) continue;
        const int pouch = !strcmp(table, "PouchActorInfo");
        if (pouch && e->kind != K_ITEM) continue;
        const ModJson *rows = mod_json_get(e->json, "rows");
        const ModJson *set = pouch && mod_json_get(e->json, "pouch") ? mod_json_get(e->json, "pouch") : mod_json_get(rows, table);
        putf(&b, "%s\n  {\"op\": \"add\", \"key\": ", any++ ? "," : "");
        put_str(&b, e->name);
        puts_(&b, ", \"from\": ");
        put_str(&b, str_field(e->json, "from"));
        const char *model = str_field(e->json, "model");
        char project[MOD_CONTENT_NAME];   /* (a skin's model: its own project, the copied model's file) */
        const int skin = mod_json_get(e->json, "skin") != NULL;
        snprintf(project, sizeof project, "%s_%s", c->word, e->id);
        if (set || ((model || skin) && !strcmp(table, "ActorInfo"))) {
            puts_(&b, ", \"set\": {");
            int n = 0;
            if (model && !strcmp(table, "ActorInfo")) {   /* (the row says the model too: its project and file) */
                puts_(&b, "\"ModelProjectName\": "), put_str(&b, model);
                puts_(&b, ", \"FmdbName\": "), put_str(&b, model);
                n = 2;
            } else if (skin && !strcmp(table, "ActorInfo")) {
                puts_(&b, "\"ModelProjectName\": "), put_str(&b, project);
                n = 1;
            }
            for (const ModJson *m = set ? set->child : NULL; m; m = m->next) {
                if (model && !strcmp(table, "ActorInfo") && (!strcmp(m->key, "ModelProjectName") || !strcmp(m->key, "FmdbName")))
                    continue;   /* (the model's names win) */
                if (skin && !strcmp(table, "ActorInfo") && !strcmp(m->key, "ModelProjectName")) continue;
                if (n++) puts_(&b, ", ");
                put_str(&b, m->key), puts_(&b, ": "), put_raw(&b, e, m);
            }
            puts_(&b, "}");
        }
        puts_(&b, "}");
    }
    puts_(&b, "\n]}\n");
    char rel[96];
    snprintf(rel, sizeof rel, "patches/rows-%s.json", table);
    const int ok = !any || emit(o, rel, &b);
    free(b.p);
    return ok;
}

/* one text set op for label, when v has a text for the archive */
static int text_op(Buf *b, int *any, const char *label, const ModJson *v, const char *archive, const char *dflt) {
    const char *t = text_for(v, archive, dflt);
    if (!t) return 0;
    putf(b, "%s\n  {\"op\": \"set\", \"label\": ", (*any)++ ? "," : "");
    put_str(b, label);
    puts_(b, ", \"text\": ");
    put_str(b, t);
    puts_(b, "}");
    return 1;
}

static int texts_patches(const ModContent *c, const ModContentGame *g, Out *o) {
    /* the message files the texts name, the items' first (ActorMsg/PouchContent.msbt), each once */
    const char *files[MOD_CONTENT_DECLS + 1];
    int nfiles = 0;
    for (int i = 0; i < c->n; i++) {
        const char *f = c->v[i].kind == K_ITEM ? "ActorMsg/PouchContent.msbt" : c->v[i].kind == K_TEXT ? str_field(c->v[i].json, "file") : NULL;
        int seen = 0;
        for (int k = 0; f && k < nfiles && !seen; k++) seen = !strcmp(files[k], f);
        if (f && !seen) files[nfiles++] = f;
    }
    for (int a = 0; a < g->nmals; a++)
        for (int f = 0; f < nfiles; f++) {
            Buf b = {0};
            int any = 0;
            puts_(&b, "{\"description\": \"the content stage: texts\", \"target\": ");
            put_str(&b, g->mals[a]);
            puts_(&b, ", \"file\": ");
            put_str(&b, files[f]);
            puts_(&b, ", \"texts\": [");
            for (int i = 0; i < c->n; i++) {
                const Decl *e = &c->v[i];
                char label[MOD_CONTENT_NAME + 24];
                if (e->kind == K_ITEM && !strcmp(files[f], "ActorMsg/PouchContent.msbt")) {
                    const ModJson *name = mod_json_get(e->json, "name"), *desc = mod_json_get(e->json, "description"),
                                  *get = mod_json_get(e->json, "getMessage");
                    snprintf(label, sizeof label, "%s_Name", e->name), text_op(&b, &any, label, name, g->mals[a], c->lang);
                    snprintf(label, sizeof label, "%s_Caption", e->name), text_op(&b, &any, label, desc, g->mals[a], c->lang);
                    snprintf(label, sizeof label, "%s_GetCaption", e->name), text_op(&b, &any, label, desc, g->mals[a], c->lang);
                    snprintf(label, sizeof label, "%s_GetMessage", e->name), text_op(&b, &any, label, get ? get : name, g->mals[a], c->lang);
                } else if (e->kind == K_TEXT && !strcmp(files[f], str_field(e->json, "file"))) {
                    text_op(&b, &any, str_field(e->json, "label"), mod_json_get(e->json, "text"), g->mals[a], c->lang);
                }
            }
            puts_(&b, "\n]}\n");
            char rel[160], code[LANG_KEYS][24];
            lang_keys(g->mals[a], NULL, code);
            snprintf(rel, sizeof rel, "patches/texts-%s-%d.json", code[0], f);
            const int ok = !any || emit(o, rel, &b);
            free(b.p);
            if (!ok) return 0;
        }
    return 1;
}

static uint32_t srt_hash(const double *v, int n) {   /* (the game's rule for SRTHash is not known: docs/dev/reference/content.md) */
    uint32_t h = 0x811c9dc5u;
    for (int i = 0; i < n; i++) {
        const float f = (float)v[i];
        unsigned char b[4];
        memcpy(b, &f, 4);
        for (int k = 0; k < 4; k++) h = (h ^ b[k]) * 0x01000193u;
    }
    return h;
}

static void numbers(const ModJson *v, double *out, double scale, double dflt) {
    int i = 0;
    for (const ModJson *m = v ? v->child : NULL; m && i < 3; m = m->next) out[i++] = m->num * scale;
    for (; i < 3; i++) out[i] = dflt;
}

/* the changes of the game's placements: a patch of set ops for each map file they change, in their order */
static int change_patches(const ModContent *c, Out *o) {
    const char **files = (const char **)malloc(sizeof *files * (size_t)(c->n + 1));
    int nfiles = 0;
    if (!files) return 0;
    for (int i = 0; i < c->n; i++) {
        if (c->v[i].kind != K_CHANGE) continue;
        const char *f = str_field(c->v[i].json, "file");
        int seen = 0;
        for (int k = 0; k < nfiles && !seen; k++) seen = !strcmp(files[k], f);
        if (!seen) files[nfiles++] = f;
    }
    for (int f = 0; f < nfiles; f++) {
        Buf b = {0};
        int any = 0;
        puts_(&b, "{\"description\": \"the content stage: changed placements\", \"target\": ");
        put_str(&b, files[f]);
        puts_(&b, ", \"placements\": [");
        for (int i = 0; i < c->n; i++) {
            const Decl *e = &c->v[i];
            if (e->kind != K_CHANGE || strcmp(files[f], str_field(e->json, "file"))) continue;
            const ModJson *actor = mod_json_get(e->json, "actor"), *params = mod_json_get(e->json, "params");
            if (actor) {
                putf(&b, "%s\n  {\"op\": \"set\", \"hash\": \"%s\", \"path\": \"Gyaml\", \"value\": ", any++ ? "," : "", e->name);
                put_raw(&b, e, actor);
                puts_(&b, "}");
            }
            for (const ModJson *m = params ? params->child : NULL; m; m = m->next) {
                putf(&b, "%s\n  {\"op\": \"set\", \"hash\": \"%s\", \"path\": \"Dynamic/%s\", \"value\": ", any++ ? "," : "",
                     e->name, m->key);
                put_raw(&b, e, m);
                puts_(&b, "}");
            }
        }
        puts_(&b, "\n]}\n");
        char rel[64];
        snprintf(rel, sizeof rel, "patches/change-%d.json", f);
        const int ok = !any || emit(o, rel, &b);
        free(b.p);
        if (!ok) return free(files), 0;
    }
    free(files);
    return 1;
}

static int place_patches(const ModContent *c, Out *o) {
    /* each map file the placements go into, once, in their order */
    char (*files)[200] = (char (*)[200])malloc(sizeof *files * (size_t)(2 * c->n + 1));
    int nfiles = 0;
    if (!files) return 0;
    for (int i = 0; i < c->n; i++) {
        if (c->v[i].kind != K_PLACE) continue;
        const char *map = str_field(c->v[i].json, "map"), *age = str_field(c->v[i].json, "age"), *layer = str_field(c->v[i].json, "layer");
        const int child = !age || strcmp(age, "adult"), adult = !age || strcmp(age, "child");
        for (int a = 0; a < 2; a++) {
            if (!(a ? adult : child)) continue;
            char f[200];
            snprintf(f, sizeof f, "Banc/%s/%s_%s_%s.bcett.byml.zs", map, map, a ? "Adult" : "Child",
                     layer && !strcmp(layer, "static") ? "Static" : "Dynamic");
            int seen = 0;
            for (int k = 0; k < nfiles && !seen; k++) seen = !strcmp(files[k], f);
            if (!seen) snprintf(files[nfiles++], 200, "%s", f);
        }
    }
    for (int f = 0; f < nfiles; f++) {
        Buf b = {0};
        int any = 0;
        puts_(&b, "{\"description\": \"the content stage: placements\", \"target\": ");
        put_str(&b, files[f]);
        puts_(&b, ", \"placements\": [");
        for (int i = 0; i < c->n; i++) {
            const Decl *e = &c->v[i];
            if (e->kind != K_PLACE) continue;
            const char *map = str_field(e->json, "map"), *age = str_field(e->json, "age"), *layer = str_field(e->json, "layer");
            char mine[2][200];
            snprintf(mine[0], 200, "Banc/%s/%s_Child_%s.bcett.byml.zs", map, map, layer && !strcmp(layer, "static") ? "Static" : "Dynamic");
            snprintf(mine[1], 200, "Banc/%s/%s_Adult_%s.bcett.byml.zs", map, map, layer && !strcmp(layer, "static") ? "Static" : "Dynamic");
            const int child = !age || strcmp(age, "adult"), adult = !age || strcmp(age, "child");
            if (!((child && !strcmp(files[f], mine[0])) || (adult && !strcmp(files[f], mine[1])))) continue;
            double t[3], r[3], s[3], srt[9];
            numbers(mod_json_get(e->json, "position"), t, 1, 0);
            numbers(mod_json_get(e->json, "rotation"), r, 3.14159265358979323846 / 180.0, 0);
            numbers(mod_json_get(e->json, "scale"), s, 1, 1);
            for (int k = 0; k < 3; k++) srt[k] = s[k], srt[3 + k] = r[k], srt[6 + k] = t[k];
            putf(&b, "%s\n  {\"op\": \"add\", \"hash\": \"0x%016llx\", \"value\": {\"Gyaml\": ", any++ ? "," : "",
                 (unsigned long long)mod_content_place_hash(c->mod, files[f], e->id));
            put_str(&b, str_field(e->json, "actor"));
            putf(&b, ", \"SRTHash\": %u, \"Translate\": [%.9g, %.9g, %.9g]", (unsigned)srt_hash(srt, 9), t[0], t[1], t[2]);
            if (mod_json_get(e->json, "rotation")) putf(&b, ", \"Rotate\": [%.9g, %.9g, %.9g]", r[0], r[1], r[2]);
            if (mod_json_get(e->json, "scale")) putf(&b, ", \"Scale\": [%.9g, %.9g, %.9g]", s[0], s[1], s[2]);
            const ModJson *params = mod_json_get(e->json, "params");
            if (params && params->count) puts_(&b, ", \"Dynamic\": "), put_raw(&b, e, params);
            puts_(&b, "}}");
        }
        puts_(&b, "\n]}\n");
        char rel[64];
        snprintf(rel, sizeof rel, "patches/place-%d.json", f);
        const int ok = !any || emit(o, rel, &b);
        free(b.p);
        if (!ok) return free(files), 0;
    }
    free(files);
    return 1;
}

/* a tree of the mod's whose name the value is (a component's value that names a tree: content.tree's result), NULL none */
static const Decl *tree_named(const ModContent *c, const ModJson *v) {
    if (!v || v->type != MOD_JSON_STRING) return NULL;
    for (int i = 0; i < c->n; i++)
        if (c->v[i].kind == K_TREE && !strcmp(c->v[i].name, v->str)) return &c->v[i];
    return NULL;
}
/* a component change's value: as written, a tree's name made the reference the game reads ("Work/AI/Root/<name>.ain") */
static void put_value(Buf *b, const ModContent *c, const Decl *e, const ModJson *v) {
    const Decl *t = tree_named(c, v);
    if (t) putf(b, "\"Work/AI/Root/%s.ain\"", t->name);
    else put_raw(b, e, v);
}

static int pack_specs(const ModContent *c, Out *o) {
    for (int i = 0; i < c->n; i++) {
        const Decl *e = &c->v[i];
        if (e->kind > K_ACTOR) continue;
        Buf b = {0};
        putf(&b, "longshot content pack 1\nname %s\nfrom %s\n", e->name, str_field(e->json, "from"));
        const ModJson *lists[2] = {mod_json_get(e->json, "params"), mod_json_get(e->json, "components")};
        const ModJson *mi = NULL;   /* (the ModelInfo component's changes, written with the model's names) */
        const char *model = str_field(e->json, "model");
        const ModJson *skin = mod_json_get(e->json, "skin");
        const Decl *trees[64];
        int ntrees = 0;
        for (int l = 0; l < 2; l++)
            for (const ModJson *m = lists[l] ? lists[l]->child : NULL; m; m = m->next) {
                char ref[80], stem[72];
                /* (params name the reference with "Ref" added when it is left out; components as written, the pack's
                   builder trying it then with "Ref") */
                snprintf(ref, sizeof ref, "%s%s", m->key, l == 0 && !tail(m->key, "Ref") ? "Ref" : "");
                ref_stem(m->key, stem, sizeof stem);
                if ((model || skin) && !strcmp(stem, "ModelInfo")) {
                    mi = m;
                    continue;
                }
                putf(&b, "component %s packs/%s/%s.json\n", ref, e->name, ref);
                Buf p = {0};
                puts_(&p, "{\"target\": \"component\", \"ops\": [");
                int n = 0;
                for (const ModJson *k = m->child; k; k = k->next) {
                    putf(&p, "%s\n  {\"op\": \"set\", \"path\": ", n++ ? "," : "");
                    put_str(&p, k->key), puts_(&p, ", \"value\": "), put_value(&p, c, e, k), puts_(&p, "}");
                    const Decl *t = tree_named(c, k);
                    int seen = 0;
                    for (int q = 0; t && q < ntrees && !seen; q++) seen = trees[q] == t;
                    if (t && !seen && ntrees < 64) trees[ntrees++] = t;
                }
                puts_(&p, "\n]}\n");
                char rel[200];
                snprintf(rel, sizeof rel, "packs/%s/%s.json", e->name, ref);
                const int ok = !n || emit(o, rel, &p);
                free(p.p);
                if (!ok) return free(b.p), 0;
            }
        const ModJson *add = mod_json_get(e->json, "add"), *rem = mod_json_get(e->json, "remove");
        for (const ModJson *a = add ? add->child : NULL; a; a = a->next) {
            const char *file = str_field(a, "file");
            putf(&b, "%s %s %s\n", file ? "add-file" : "add-from", str_field(a, "ref"), file ? file : str_field(a, "from"));
        }
        for (const ModJson *r = rem ? rem->child : NULL; r; r = r->next) putf(&b, "remove %s\n", r->str);
        for (int q = 0; q < ntrees; q++)   /* (each tree a component names, made into the pack: its changes, its member) */
            putf(&b, "tree %s trees/%s.json AI/%s.ainb\n", trees[q]->id, trees[q]->name, trees[q]->name);
        if (model) {   /* the ModelInfo component: its model names, and the params' changes of it */
            putf(&b, "component ModelInfoRef packs/%s/ModelInfoRef.json\nmodel %s %s\n", e->name, model, model);
            Buf p = {0};
            puts_(&p, "{\"target\": \"component\", \"ops\": [\n  {\"op\": \"set\", \"path\": \"ModelProjectName\", \"value\": ");
            put_str(&p, model);
            puts_(&p, "},\n  {\"op\": \"set\", \"path\": \"FmdbName\", \"value\": ");
            put_str(&p, model);
            puts_(&p, "}");
            for (const ModJson *k = mi ? mi->child : NULL; k; k = k->next) {
                puts_(&p, ",\n  {\"op\": \"set\", \"path\": ");
                put_str(&p, k->key), puts_(&p, ", \"value\": "), put_value(&p, c, e, k), puts_(&p, "}");
            }
            puts_(&p, "\n]}\n");
            char rel[200];
            snprintf(rel, sizeof rel, "packs/%s/ModelInfoRef.json", e->name);
            const int ok = emit(o, rel, &p);
            free(p.p);
            if (!ok) return free(b.p), 0;
        }
        const ModJson *anims = mod_json_get(e->json, "animations");
        if (anims) {   /* the Animation component's AnimationResources: each file's project, first ones in their order */
            putf(&b, "component AnimationRef packs/%s/AnimationRef.json\n", e->name);
            Buf p = {0};
            puts_(&p, "{\"target\": \"component\", \"ops\": [");
            int k = 0, first = 0;
            for (const ModJson *m = anims->child; m; m = m->next, k++) {
                char path[40];
                if (anim_last(m)) snprintf(path, sizeof path, "AnimationResources/-");
                else snprintf(path, sizeof path, "AnimationResources/%d", first++);
                putf(&p, "%s\n  {\"op\": \"add\", \"path\": \"%s\", \"value\": {\"ModelProjectName\": \"%s_%s_A%d\"}}", k ? "," : "", path,
                     c->word, e->id, k);
                putf(&b, "anim Model/%s_%s_A%d.anim.bfres.zs\n", c->word, e->id, k);
            }
            puts_(&p, "\n]}\n");
            char prel[200];
            snprintf(prel, sizeof prel, "packs/%s/AnimationRef.json", e->name);
            const int pok = emit(o, prel, &p);
            free(p.p);
            if (!pok) return free(b.p), 0;
        }
        if (skin) {   /* the ModelInfo component's project, the params' changes of it, and each texture's image */
            char project[MOD_CONTENT_NAME];
            snprintf(project, sizeof project, "%s_%s", c->word, e->id);
            putf(&b, "component ModelInfoRef packs/%s/ModelInfoRef.json\nskin-model %s\n", e->name, project);
            int k = 0;
            for (const ModJson *m = skin->child; m; m = m->next, k++)
                putf(&b, "skin %s %s skins/%s/%d.png\n", m->key, skin_format(m), e->name, k);
            Buf p = {0};
            puts_(&p, "{\"target\": \"component\", \"ops\": [\n  {\"op\": \"set\", \"path\": \"ModelProjectName\", \"value\": ");
            put_str(&p, project);
            puts_(&p, "}");
            for (const ModJson *q = mi ? mi->child : NULL; q; q = q->next) {
                puts_(&p, ",\n  {\"op\": \"set\", \"path\": ");
                put_str(&p, q->key), puts_(&p, ", \"value\": "), put_value(&p, c, e, q), puts_(&p, "}");
            }
            puts_(&p, "\n]}\n");
            char prel[200];
            snprintf(prel, sizeof prel, "packs/%s/ModelInfoRef.json", e->name);
            const int pok = emit(o, prel, &p);
            free(p.p);
            if (!pok) return free(b.p), 0;
        }
        char rel[120];
        snprintf(rel, sizeof rel, "packs/%s.txt", e->name);
        const int ok = emit(o, rel, &b);
        free(b.p);
        if (!ok) return 0;
    }
    return 1;
}

int mod_content_adds_nodes(const ModContent *c) {
    for (int i = 0; c && i < c->n; i++) {
        const ModJson *add = c->v[i].kind == K_TREE ? mod_json_get(c->v[i].json, "add") : NULL;
        if (add && add->count) return 1;
    }
    return 0;
}

/* each tree's changes (trees/<name>.json), for the packs of the actors that name it: {"tree": 1, "name", "from", "add"
   (when it has new nodes), "patch"} */
static int tree_specs(const ModContent *c, Out *o) {
    for (int i = 0; i < c->n; i++) {
        const Decl *e = &c->v[i];
        if (e->kind != K_TREE) continue;
        Buf b = {0};
        puts_(&b, "{\"tree\": 1, \"name\": ");
        put_str(&b, e->name);
        puts_(&b, ", \"from\": ");
        put_str(&b, str_field(e->json, "from"));
        const ModJson *add = mod_json_get(e->json, "add");
        if (add && add->count) puts_(&b, ", \"add\": "), put_raw(&b, e, add);
        puts_(&b, ", \"patch\": ");
        const ModJson *patch = mod_json_get(e->json, "patch");
        if (patch) put_raw(&b, e, patch);
        else puts_(&b, "[]");
        puts_(&b, "}\n");
        char rel[120];
        snprintf(rel, sizeof rel, "trees/%s.json", e->name);
        const int ok = emit(o, rel, &b);
        free(b.p);
        if (!ok) return 0;
    }
    return 1;
}

/* the flag list's patch: each flag added (mod_patch.h "flags") */
static int flags_patch(const ModContent *c, const ModContentGame *g, Out *o) {
    if (!g->game_data_list) return 1;
    Buf b = {0};
    int any = 0;
    puts_(&b, "{\"description\": \"the content stage: new flags\", \"target\": ");
    put_str(&b, g->game_data_list);
    puts_(&b, ", \"flags\": [");
    for (int i = 0; i < c->n; i++) {
        if (c->v[i].kind != K_FLAG) continue;
        puts_(&b, any++ ? ",\n  " : "\n  ");
        flag_op(&b, &c->v[i], c->v[i].json, c->v[i].name);
    }
    puts_(&b, "\n]}\n");
    const int ok = !any || emit(o, "patches/flags.json", &b);
    free(b.p);
    return ok;
}

static int assets(const ModContent *c, Out *o) {
    for (int i = 0; i < c->n && !o->stopped; i++) {
        const Decl *e = &c->v[i];
        const ModJson *skin = e->kind <= K_ACTOR ? mod_json_get(e->json, "skin") : NULL;
        int k = 0;
        for (const ModJson *m = skin ? skin->child : NULL; m; m = m->next, k++) {   /* (a skin's images, for the pack's step) */
            char rel[300];
            snprintf(rel, sizeof rel, "skins/%s/%d.png", e->name, k);
            if (!o->put(rel, NULL, 0, skin_file(m), o->ctx)) return o->stopped = 1, 0;
        }
        const ModJson *anims = e->kind <= K_ACTOR ? mod_json_get(e->json, "animations") : NULL;
        k = 0;
        for (const ModJson *m = anims ? anims->child : NULL; m; m = m->next, k++) {   /* (a plain .anim.bfres made a frame: "zs:<file>") */
            char rel[300], from[400];
            snprintf(rel, sizeof rel, "romfs/Model/%s_%s_A%d.anim.bfres.zs", c->word, e->id, k);
            snprintf(from, sizeof from, "%s%s", tail(anim_file(m), ".zs") ? "" : "zs:", anim_file(m));
            if (!o->put(rel, NULL, 0, from, o->ctx)) return o->stopped = 1, 0;
        }
        if (e->kind != K_MODEL) continue;
        char rel[300];
        snprintf(rel, sizeof rel, "romfs/Model/%s.%s.bfres.zs", e->name, e->name);
        if (!o->put(rel, NULL, 0, str_field(e->json, "file"), o->ctx)) return o->stopped = 1, 0;
        const ModJson *tex = mod_json_get(e->json, "textures");
        for (const ModJson *t = tex ? tex->child : NULL; t; t = t->next) {   /* (a PNG made a BNTX: "bntx:<format>:<file>") */
            char name[300], from[400];
            texture_name_of(model_texture_file(t), name, sizeof name);
            snprintf(rel, sizeof rel, "romfs/Tex/%.250s.bntx.zs", name);
            if (tail(model_texture_file(t), ".png")) model_png_from(t, from, sizeof from);
            else snprintf(from, sizeof from, "%s", model_texture_file(t));
            if (!o->put(rel, NULL, 0, from, o->ctx)) return o->stopped = 1, 0;
        }
    }
    return 1;
}

int mod_content_outputs(const ModContent *c, const ModContentGame *g, ModContentPut *putfn, void *ctx, char *why, size_t why_cap) {
    Out o = {putfn, ctx, 0};
    int ok = 1;
    const char *paths[3] = {g->actor_info, g->game_actor_info, g->pouch_actor_info};
    for (int t = 0; ok && t < 3; t++)
        if (paths[t]) ok = rows_patch(c, paths[t], tables[t], &o);
    ok = ok && texts_patches(c, g, &o) && place_patches(c, &o) && change_patches(c, &o) && flags_patch(c, g, &o) && pack_specs(c, &o) && tree_specs(c, &o) &&
              assets(c, &o);
    if (!ok) say(why, why_cap, o.stopped ? "an output could not be written" : "out of memory");
    {   /* plan.json last: its presence says the outputs are whole */
        size_t n = 0;
        char *plan = ok ? mod_content_plan(c, &n) : NULL;
        if (ok && (!plan || !putfn("plan.json", (const uint8_t *)plan, n, NULL, ctx))) ok = say(why, why_cap, "the plan could not be written");
        free(plan);
    }
    return ok;
}
