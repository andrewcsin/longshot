/* (longshot) A new actor's pack, made of a copy of the pack of the actor it copies: host/mod_content.h has the rules.
   (A file of its own: it reads BYML and typed patches, mod_patch.h, whose JSON is not mod_json.h's.) */
#include "mod_content.h"
#include "byml.h"
#include "mod_patch.h"
#include "restbl.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define strdup _strdup   /* (the C runtime's own name: the Windows build links without oldnames.lib, issue 439) */
#endif

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

enum { COMPONENTS = 64, CHAIN = 16 };
typedef struct {
    char name[MOD_CONTENT_NAME], from[MOD_CONTENT_NAME];
    char ref[COMPONENTS][80], file[COMPONENTS][300];
    int n;
} Spec;

static int read_spec(const char *t, size_t n, Spec *s) {
    memset(s, 0, sizeof *s);
    char line[512];
    size_t at = 0;
    int first = 1;
    while (at < n) {
        size_t e = at;
        while (e < n && t[e] != '\n') e++;
        const size_t len = e - at < sizeof line - 1 ? e - at : sizeof line - 1;
        memcpy(line, t + at, len), line[len] = 0;
        at = e + 1;
        if (first) {
            if (strcmp(line, "longshot content pack 1")) return 0;
            first = 0;
        } else if (!strncmp(line, "name ", 5)) {
            if (snprintf(s->name, sizeof s->name, "%s", line + 5) >= (int)sizeof s->name) return 0;
        } else if (!strncmp(line, "from ", 5)) {
            if (snprintf(s->from, sizeof s->from, "%s", line + 5) >= (int)sizeof s->from) return 0;
        } else if (!strncmp(line, "component ", 10) && s->n < COMPONENTS) {
            const char *sp = strchr(line + 10, ' ');
            if (!sp) return 0;
            snprintf(s->ref[s->n], sizeof s->ref[0], "%.*s", (int)(sp - line - 10), line + 10);
            snprintf(s->file[s->n], sizeof s->file[0], "%s", sp + 1);
            s->n++;
        }   /* ("model ...": said for the log; its ModelInfo change is a component's) */
    }
    return !first && s->name[0] && s->from[0];
}

int mod_content_pack_names(const char *spec, size_t spec_n, char *name, size_t name_cap, char *from, size_t from_cap) {
    Spec *s = (Spec *)malloc(sizeof *s);
    const int ok = s && read_spec(spec, spec_n, s);
    if (ok) snprintf(name, name_cap, "%s", s->name), snprintf(from, from_cap, "%s", s->from);
    free(s);
    return ok;
}

typedef struct { const char *name; const uint8_t *data; size_t size; int found; } Find;
static void find_one(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (strcmp(name, f->name)) return;
    f->data = data, f->size = size, f->found++;
}
static int member(const uint8_t *p, size_t n, const char *name, Byml *doc) {
    Find f = {name, NULL, 0, 0};
    const char *why = NULL;
    return restbl_sarc_each(p, n, find_one, &f) && f.found == 1 && byml_read(f.data, f.size, doc, &why);
}

static const BymlNode *child(const BymlNode *d, const char *key) {
    const int at = d && d->type == BYML_DICT ? byml_dict_find(d, key) : -1;
    return at >= 0 ? d->items[at] : NULL;
}
static const char *str_of(const BymlNode *n) { return n && n->type == BYML_STRING ? n->str : NULL; }

/* "Work/Actor/X.engine__actor__ActorParam.gyml" -> "Actor/X.engine__actor__ActorParam.bgyml" (a $parent's member) */
static int work_member(const char *work, char *out, size_t cap) {
    if (strncmp(work, "Work/", 5) || strlen(work) < 10 || strcmp(work + strlen(work) - 5, ".gyml")) return 0;
    return snprintf(out, cap, "%.*s.bgyml", (int)(strlen(work) - 5 - 5), work + 5) < (int)cap;
}

/* the reference `ref` (Components/<ref>) of the actor `from` in the pack, following its $parent: its member path, 1 */
static int resolve_ref(const uint8_t *pack, size_t n, const char *from, const char *ref, char *out, size_t cap) {
    char m[300];
    snprintf(m, sizeof m, "Actor/%s.engine__actor__ActorParam.bgyml", from);
    for (int depth = 0; depth < CHAIN; depth++) {
        Byml doc;
        if (!member(pack, n, m, &doc)) return 0;
        const char *v = str_of(child(child(doc.root, "Components"), ref));
        const char *parent = str_of(child(doc.root, "$parent"));
        int ok = 0;
        if (v) ok = snprintf(out, cap, "%s", v[0] == '?' ? v + 1 : v) < (int)cap;
        else if (parent && work_member(parent, m, sizeof m)) ok = -1;
        byml_free(&doc);
        if (ok >= 0) return ok;
    }
    return 0;
}

static BymlNode *string_node(const char *s) {
    BymlNode *n = byml_new(BYML_STRING);
    if (!n || !(n->str = strdup(s))) return byml_node_free(n), NULL;
    n->len = strlen(s);
    return n;
}

typedef struct { int failed; char *why; size_t cap; } Fail;
static void op_fail(int use, int op, const char *why, void *ctx) {
    (void)use;
    Fail *f = (Fail *)ctx;
    if (!f->failed++) say(f->why, f->cap, "op %d: %s", op + 1, why);
}

int mod_content_pack(const uint8_t *base, size_t base_n, const char *spec_text, size_t spec_n, ModContentRead *read, void *ctx,
                     uint8_t **out, size_t *out_n, char *why, size_t why_cap) {
    *out = NULL, *out_n = 0;
    Spec *s = (Spec *)calloc(1, sizeof *s);
    if (!s) return say(why, why_cap, "out of memory");
    if (!read_spec(spec_text, spec_n, s)) return free(s), say(why, why_cap, "not a pack spec");
    char from_param[300], new_param[300];
    snprintf(from_param, sizeof from_param, "Actor/%s.engine__actor__ActorParam.bgyml", s->from);
    snprintf(new_param, sizeof new_param, "Actor/%s.engine__actor__ActorParam.bgyml", s->name);
    Byml src;
    if (!member(base, base_n, from_param, &src)) {
        free(s);
        return say(why, why_cap, "the pack of %s has no %s to copy", "the actor it copies", from_param);
    }
    /* the new ActorParam: the copied one's as its parent, the changed components' references */
    Byml doc = {src.big_endian, src.version, byml_new(BYML_DICT)};
    byml_free(&src);
    BymlNode *comps = byml_new(BYML_DICT);
    char parent[400];
    snprintf(parent, sizeof parent, "Work/Actor/%s.engine__actor__ActorParam.gyml", s->from);
    BymlNode *pn = string_node(parent);
    int ok = doc.root && comps && pn && byml_insert(doc.root, -1, "$parent", 0, pn);
    if (!ok) byml_node_free(pn);
    uint8_t *made[COMPONENTS + 1] = {0};
    char names[COMPONENTS + 1][400];
    RestblPut puts[COMPONENTS + 1];
    int nputs = 0;
    for (int i = 0; ok && i < s->n; i++) {
        char from_member[300];
        if (!resolve_ref(base, base_n, s->from, s->ref[i], from_member, sizeof from_member)) {
            ok = say(why, why_cap, "%s has no component %s (in its parameters or its parents')", s->from, s->ref[i]);
            break;
        }
        Byml comp;
        if (!member(base, base_n, from_member, &comp)) {
            ok = say(why, why_cap, "%s's component %s (%s) is not in its pack", s->from, s->ref[i], from_member);
            break;
        }
        size_t tn = 0;
        char *text = read(s->file[i], &tn, ctx), pwhy[256];
        ModPatch p;
        if (!text || !mod_patch_parse(text, tn, &p, pwhy, sizeof pwhy)) {
            ok = say(why, why_cap, "the changes of %s: %s", s->ref[i], text ? pwhy : "cannot be read");
            free(text);
            byml_free(&comp);
            break;
        }
        free(text);
        for (int k = 0; ok && k < p.nops; k++) {   /* (a set where the file has the key, else an add: a key its parent gives) */
            ModPatchOp one = p.ops[k];
            ModPatch single = p;
            single.ops = &one, single.nops = 1;
            ModPatchUse use = {&single, 0};
            Fail f = {0, NULL, 0};
            if (mod_patch_apply(&comp, &use, 1, op_fail, &f) == 1) continue;
            one.op = MOD_PATCH_ADD;
            Fail g = {0, why, why_cap};
            if (mod_patch_apply(&comp, &use, 1, op_fail, &g) != 1) {
                char hold[200];
                snprintf(hold, sizeof hold, "%s", why);
                ok = say(why, why_cap, "%s's change %s: %s", s->ref[i], p.ops[k].path, hold);
            }
        }
        mod_patch_free(&p);
        /* under the new name: the copied file's folder, the new name, the copied file's type */
        const char *slash = strrchr(from_member, '/'), *dot = strchr(slash ? slash : from_member, '.');
        if (ok && dot)
            snprintf(names[nputs], sizeof names[0], "%.*s%s%s", slash ? (int)(slash - from_member + 1) : 0, from_member, s->name, dot);
        else if (ok)
            ok = say(why, why_cap, "%s's component %s has no type in its name", s->from, from_member);
        size_t mn = 0;
        if (ok && !(made[nputs] = byml_write(&comp, &mn))) ok = say(why, why_cap, "%s would be too large", names[nputs]);
        byml_free(&comp);
        if (!ok) break;
        char ref[420];
        if (snprintf(ref, sizeof ref, "?%s", names[nputs]) >= (int)sizeof ref) {
            ok = say(why, why_cap, "%s's name is too long", names[nputs]);
            break;
        }
        BymlNode *rn = string_node(ref);
        if (!rn || !byml_insert(comps, -1, s->ref[i], 0, rn)) {
            byml_node_free(rn);
            ok = say(why, why_cap, "a component twice, or out of memory");
            break;
        }
        puts[nputs] = (RestblPut){names[nputs], made[nputs], mn, 0, 0};
        nputs++;
    }
    if (ok && comps->n) {
        ok = byml_insert(doc.root, -1, "Components", 0, comps);
        if (ok) comps = NULL;
    }
    byml_node_free(comps);
    size_t an = 0;
    uint8_t *param = ok ? byml_write(&doc, &an) : NULL;
    if (ok && !param) ok = say(why, why_cap, "out of memory");
    byml_free(&doc);
    if (ok) {
        puts[nputs++] = (RestblPut){new_param, param, an, 0, 0};
        const int r = restbl_sarc_put(base, base_n, puts, nputs, (size_t)256 << 20, out, out_n);
        if (r != RESTBL_MERGED) ok = say(why, why_cap, r == RESTBL_UNREADABLE ? "the copied pack is not an archive this reads"
                                                       : r == RESTBL_TOO_LARGE ? "the pack would be too large" : "nothing was put in");
        for (int i = 0; ok && i < nputs; i++)
            if (puts[i].status != RESTBL_PUT_ADDED && puts[i].status != RESTBL_PUT_REPLACED)
                ok = say(why, why_cap, "%s could not go into the pack (its name)", puts[i].name);
        if (!ok) free(*out), *out = NULL, *out_n = 0;
    }
    free(param);
    for (int i = 0; i < COMPONENTS + 1; i++) free(made[i]);
    free(s);
    return ok;
}
