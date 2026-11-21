/* (longshot) A new actor's pack, made of a copy of the pack of the actor it copies: host/mod_content.h has the rules.
   (A file of its own: it reads BYML and typed patches, mod_patch.h, whose JSON is not mod_json.h's.)

   What the game's packs say, read on the player's PC (docs/dev/reference/actor-components.md):
   - An actor's entry point is Actor/<name>.engine__actor__ActorParam.bgyml: "$parent" (Work/Actor/<parent>...gyml) and
     "Components", each reference's value "?<member path>" (the "?" on almost every one) or "" (the game's own way to
     take a parent's component away: some 1,900 of the game's ActorParams do it).
   - A component file has a "$parent" of its own, and values that name other files as "Work/<path>.gyml": the member
     <path>.bgyml of the same pack (LifeParam's "LifeParameters", where an enemy's MaxLife is).
   A component change's path may go through such a reference ("LifeParameters/MaxLife"): the file it names is copied under
   the new actor's name, the change made there, and the copy's reference names the copy. */
#include "mod_content.h"
#include "byml.h"
#include "mod_ainb.h"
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

enum { COMPONENTS = 64, CHAIN = 16, PUTS = 512, FOLLOW_DEPTH = 4, LINE = 700 };
enum { L_COMPONENT, L_ADD_FILE, L_ADD_FROM, L_REMOVE, L_TREE };
typedef struct {
    int kind;
    char ref[80];
    char arg[300];   /* the patch file, the member, the donor actor, the tree's spec file */
    char arg2[300];  /* (tree) the member it goes in as */
} Line;
typedef struct {
    char name[MOD_CONTENT_NAME], from[MOD_CONTENT_NAME];
    Line line[COMPONENTS * 2];
    int n;
} Spec;

static int read_spec(const char *t, size_t n, Spec *s) {
    memset(s, 0, sizeof *s);
    char line[LINE];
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
            continue;
        }
        if (!strncmp(line, "name ", 5)) {
            if (snprintf(s->name, sizeof s->name, "%s", line + 5) >= (int)sizeof s->name) return 0;
            continue;
        }
        if (!strncmp(line, "from ", 5)) {
            if (snprintf(s->from, sizeof s->from, "%s", line + 5) >= (int)sizeof s->from) return 0;
            continue;
        }
        static const struct { const char *word; int kind, args; } kinds[] = {
            {"component ", L_COMPONENT, 2}, {"add-file ", L_ADD_FILE, 2}, {"add-from ", L_ADD_FROM, 2},
            {"remove ", L_REMOVE, 1}, {"tree ", L_TREE, 3}};
        for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
            const size_t wl = strlen(kinds[k].word);
            if (strncmp(line, kinds[k].word, wl)) continue;
            if (s->n == (int)(sizeof s->line / sizeof *s->line)) return 0;
            Line *l = &s->line[s->n];
            char a[3][300] = {"", "", ""};
            const char *p = line + wl;
            for (int i = 0; i < kinds[k].args; i++) {
                const char *sp = i + 1 < kinds[k].args ? strchr(p, ' ') : p + strlen(p);
                if (!sp || sp == p || (size_t)(sp - p) >= sizeof a[0]) return 0;
                snprintf(a[i], sizeof a[i], "%.*s", (int)(sp - p), p);
                p = *sp ? sp + 1 : sp;
            }
            l->kind = kinds[k].kind;
            if (snprintf(l->ref, sizeof l->ref, "%s", a[0]) >= (int)sizeof l->ref) return 0;
            snprintf(l->arg, sizeof l->arg, "%s", a[1]);
            snprintf(l->arg2, sizeof l->arg2, "%s", a[2]);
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

int mod_content_pack_skin(const char *spec, size_t n, char *project, size_t project_cap, ModContentSkin *s, int cap) {
    int count = 0, bad = 0;
    if (project && project_cap) project[0] = 0;
    for (size_t at = 0; at < n && !bad;) {
        size_t e = at;
        while (e < n && spec[e] != '\n') e++;
        char line[600];
        const size_t len = e - at < sizeof line - 1 ? e - at : sizeof line - 1;
        memcpy(line, spec + at, len), line[len] = 0;
        at = e + 1;
        if (!strncmp(line, "skin-model ", 11)) {
            bad = snprintf(project, project_cap, "%s", line + 11) >= (int)project_cap;
        } else if (!strncmp(line, "skin ", 5)) {
            char *t = line + 5, *f = strchr(t, ' '), *file = f ? strchr(f + 1, ' ') : NULL;
            if (!f || !file || count >= cap) return -1;
            *f = 0, *file = 0;
            ModContentSkin *k = &s[count++];
            bad = snprintf(k->texture, sizeof k->texture, "%s", t) >= (int)sizeof k->texture ||
                  snprintf(k->format, sizeof k->format, "%s", f + 1) >= (int)sizeof k->format ||
                  snprintf(k->file, sizeof k->file, "%s", file + 1) >= (int)sizeof k->file;
        }
    }
    return bad || (count && !project[0]) ? -1 : count;
}

int mod_content_pack_donors(const char *spec, size_t spec_n, char (*out)[MOD_CONTENT_NAME], int cap) {
    Spec *s = (Spec *)malloc(sizeof *s);
    int n = 0;
    if (s && read_spec(spec, spec_n, s))
        for (int i = 0; i < s->n; i++) {
            if (s->line[i].kind != L_ADD_FROM) continue;
            int seen = 0;
            for (int k = 0; k < n && !seen; k++) seen = !strcmp(out[k], s->line[i].arg);
            if (!seen && n < cap) snprintf(out[n++], MOD_CONTENT_NAME, "%.63s", s->line[i].arg);
        }
    free(s);
    return n;
}

/* ---- a pack's members */
typedef struct { const char *name; const uint8_t *data; size_t size; int found; } Find;
static void find_one(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Find *f = (Find *)ctx;
    if (strcmp(name, f->name)) return;
    f->data = data, f->size = size, f->found++;
}
static int raw_member(const uint8_t *p, size_t n, const char *name, const uint8_t **data, size_t *size) {
    Find f = {name, NULL, 0, 0};
    if (!restbl_sarc_each(p, n, find_one, &f) || f.found != 1) return 0;
    *data = f.data, *size = f.size;
    return 1;
}
static int member(const uint8_t *p, size_t n, const char *name, Byml *doc) {
    const uint8_t *d;
    size_t sz;
    const char *why = NULL;
    return raw_member(p, n, name, &d, &sz) && byml_read(d, sz, doc, &why);
}

static const BymlNode *child(const BymlNode *d, const char *key) {
    const int at = d && d->type == BYML_DICT ? byml_dict_find(d, key) : -1;
    return at >= 0 ? d->items[at] : NULL;
}
static const char *str_of(const BymlNode *n) { return n && n->type == BYML_STRING ? n->str : NULL; }

/* "Work/Actor/X.engine__actor__ActorParam.gyml" -> "Actor/X.engine__actor__ActorParam.bgyml" (a $parent's member) */
static int work_member(const char *work, char *out, size_t cap) {
    if (!work || strncmp(work, "Work/", 5) || strlen(work) < 10 || strcmp(work + strlen(work) - 5, ".gyml")) return 0;
    return snprintf(out, cap, "%.*s.bgyml", (int)(strlen(work) - 5 - 5), work + 5) < (int)cap;
}
/* the reverse: a member's Work path */
static int member_work(const char *m, char *out, size_t cap) {
    const size_t n = strlen(m);
    if (n < 7 || strcmp(m + n - 6, ".bgyml")) return 0;
    return snprintf(out, cap, "Work/%.*s.gyml", (int)(n - 6), m) < (int)cap;
}

/* the reference `ref` (Components/<ref>) of the actor `from` in the pack, following its $parent: 1 with its member path
   (empty when the actor takes it away: ""), 0 none. *ref_used: the name it has (ref, or ref + "Ref", which a component's
   change may leave out) */
static int resolve_ref(const uint8_t *pack, size_t n, const char *from, const char *ref, char *out, size_t cap,
                       char *ref_used, size_t used_cap) {
    for (int pass = 0; pass < 2; pass++) {
        char r[90];
        if (pass && (strlen(ref) >= 3 && !strcmp(ref + strlen(ref) - 3, "Ref"))) break;
        snprintf(r, sizeof r, pass ? "%sRef" : "%s", ref);
        char m[300];
        snprintf(m, sizeof m, "Actor/%s.engine__actor__ActorParam.bgyml", from);
        for (int depth = 0; depth < CHAIN; depth++) {
            Byml doc;
            if (!member(pack, n, m, &doc)) break;
            const BymlNode *v = child(child(doc.root, "Components"), r);
            const char *parent = str_of(child(doc.root, "$parent"));
            int ok = 0;
            if (v && v->type == BYML_STRING) ok = snprintf(out, cap, "%s", v->str[0] == '?' ? v->str + 1 : v->str) < (int)cap;
            else if (parent && work_member(parent, m, sizeof m)) ok = -1;
            byml_free(&doc);
            if (ok > 0 && ref_used) snprintf(ref_used, used_cap, "%s", r);
            if (ok > 0) return 1;
            if (ok == 0) break;
        }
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
    (void)use, (void)op;
    Fail *f = (Fail *)ctx;
    if (!f->failed++) say(f->why, f->cap, "%s", why);
}

/* ---- the files put into the new pack */
typedef struct {
    const uint8_t *base;
    size_t base_n;
    const char *name;          /* the new actor's */
    RestblPut puts[PUTS];
    char *names[PUTS];
    uint8_t *made[PUTS];
    int nputs;
    char *why;
    size_t cap;
} Build;

static int put_file(Build *b, const char *name, uint8_t *data, size_t n) {
    for (int i = 0; i < b->nputs; i++)
        if (!strcmp(b->names[i], name)) {
            free(data);
            return say(b->why, b->cap, "%s would be made twice (two changes name one file)", name);
        }
    if (b->nputs == PUTS) return free(data), say(b->why, b->cap, "more than %d files changed", PUTS);
    char *nm = strdup(name);
    if (!nm) return free(data), say(b->why, b->cap, "out of memory");
    b->names[b->nputs] = nm, b->made[b->nputs] = data;
    b->puts[b->nputs] = (RestblPut){nm, data, n, 0, 0};
    b->nputs++;
    return 1;
}
static int put_doc(Build *b, const char *name, const Byml *doc) {
    size_t n = 0;
    uint8_t *bytes = byml_write(doc, &n);
    if (!bytes) return say(b->why, b->cap, "%s would be too large", name);
    return put_file(b, name, bytes, n);
}
static int put_index(const Build *b, const char *name) {
    for (int i = 0; i < b->nputs; i++)
        if (!strcmp(b->names[i], name)) return i;
    return -1;
}

/* m's copy under the new actor's name: its folder, the new name, its type ("Life/LifeParameters/X.game__life__LifeParameters
   .bgyml" -> "Life/LifeParameters/<name>.game__life__LifeParameters.bgyml") */
static int renamed(const char *m, const char *name, char *out, size_t cap) {
    const char *slash = strrchr(m, '/'), *dot = strchr(slash ? slash : m, '.');
    if (!dot) return 0;
    return snprintf(out, cap, "%.*s%s%s", slash ? (int)(slash - m + 1) : 0, m, name, dot) < (int)cap;
}

/* the node at parts[0..k) (dictionaries' keys, arrays' indexes), NULL none */
static BymlNode *walk(BymlNode *n, char **parts, int k) {
    for (int i = 0; n && i < k; i++) {
        if (n->type == BYML_DICT) {
            const int at = byml_dict_find(n, parts[i]);
            n = at >= 0 ? n->items[at] : NULL;
        } else if (n->type == BYML_ARRAY) {
            char *end = NULL;
            const long at = strtol(parts[i], &end, 10);
            n = end && end != parts[i] && !*end && at >= 0 && at < n->n ? n->items[at] : NULL;
        } else {
            n = NULL;
        }
    }
    return n;
}
static int is_work_gyml(const BymlNode *n) {
    const char *s = str_of(n);
    return s && !strncmp(s, "Work/", 5) && strlen(s) > 10 && !strcmp(s + strlen(s) - 5, ".gyml");
}

/* one op on doc: a set where the file has its path, else an add (a key its parent gives) */
static int apply_one(Byml *doc, const ModPatch *p, ModPatchOp one, char *why, size_t cap) {
    ModPatch single = *p;
    single.ops = &one, single.nops = 1;
    ModPatchUse use = {&single, 0};
    if (one.op == MOD_PATCH_SET) {
        Fail f = {0, NULL, 0};
        if (mod_patch_apply(doc, &use, 1, op_fail, &f) == 1) return 1;
        one.op = MOD_PATCH_ADD;
    }
    Fail g = {0, why, cap};
    return mod_patch_apply(doc, &use, 1, op_fail, &g) == 1;
}

/* the parents' chain of a file in the pack, nearest first, as documents (each to free); how many */
static int chain_of(const uint8_t *pack, size_t pn, const Byml *doc, Byml *out, int cap) {
    int n = 0;
    const char *parent = str_of(child(doc->root, "$parent"));
    char m[300];
    while (n < cap && work_member(parent, m, sizeof m) && member(pack, pn, m, &out[n])) {
        parent = str_of(child(out[n].root, "$parent"));
        n++;
    }
    return n;
}

/* the node at parts[0..k) in doc, else in its parents' (the nearest that has it) */
static BymlNode *walk_inherited(Byml *doc, Byml *parents, int np, char **parts, int k) {
    BymlNode *n = walk(doc->root, parts, k);
    for (int q = 0; !n && q < np; q++) n = walk(parents[q].root, parts, k);
    return n;
}

/* a relative change ({"$add": x}, {"$mul": x}) made to the number at op's path: the file's, or its parent's copied into the
   file first. The node keeps its type (an integer rounded to the nearest, kept inside its range) */
static int apply_relative(Byml *doc, Byml *parents, int np, const ModPatchOp *op, int mul, double x, char *why, size_t cap) {
    BymlNode *n = walk(doc->root, op->parts, op->nparts);
    if (!n) {
        const BymlNode *inherited = walk_inherited(doc, parents, np, op->parts, op->nparts);
        BymlNode *holder = walk(doc->root, op->parts, op->nparts - 1);
        if (!inherited) return say(why, cap, "nothing at %s to change by %s", op->path, mul ? "$mul" : "$add");
        if (!holder || holder->type != BYML_DICT) return say(why, cap, "%s is its parent's and cannot be copied here", op->path);
        BymlNode *c = byml_copy(inherited);
        if (!c || !byml_insert(holder, -1, op->parts[op->nparts - 1], 0, c)) return byml_node_free(c), say(why, cap, "out of memory");
        n = c;
    }
    double v;
    float f;
    switch (n->type) {
    case BYML_INT: v = (double)(int32_t)(uint32_t)n->bits; break;
    case BYML_UINT: v = (double)(uint32_t)n->bits; break;
    case BYML_INT64: v = (double)(int64_t)n->bits; break;
    case BYML_UINT64: v = (double)n->bits; break;
    case BYML_FLOAT: {
        const uint32_t b32 = (uint32_t)n->bits;
        memcpy(&f, &b32, 4);
        v = f;
        break;
    }
    case BYML_DOUBLE: memcpy(&v, &n->bits, 8); break;
    default: return say(why, cap, "%s is not a number, so %s does not apply", op->path, mul ? "$mul" : "$add");
    }
    double r = mul ? v * x : v + x;
    if (r != r) return say(why, cap, "%s would not be a number", op->path);
    if (n->type == BYML_FLOAT || n->type == BYML_DOUBLE) {
        if (n->type == BYML_FLOAT) {
            f = (float)r;
            uint32_t b32;
            memcpy(&b32, &f, 4);
            n->bits = b32;
        } else {
            memcpy(&n->bits, &r, 8);
        }
        return 1;
    }
    r = r < 0 ? -(double)(int64_t)(-r + 0.5) : (double)(int64_t)(r + 0.5);
    const double lo = n->type == BYML_INT ? -2147483648.0 : n->type == BYML_INT64 ? -9.2e18 : 0;
    const double hi = n->type == BYML_INT ? 2147483647.0 : n->type == BYML_UINT ? 4294967295.0 : 9.2e18;
    r = r < lo ? lo : r > hi ? hi : r;
    if (n->type == BYML_INT) n->bits = (uint32_t)(int32_t)r;
    else if (n->type == BYML_UINT) n->bits = (uint32_t)r;
    else if (n->type == BYML_INT64) n->bits = (uint64_t)(int64_t)r;
    else n->bits = (uint64_t)r;
    return 1;
}

/* p's ops applied to doc: an op whose path goes through a Work reference (of the file or of its parents) is applied to
   that file's copy, made under the new actor's name, and doc's reference names the copy */
static int patch_doc(Build *b, Byml *doc, const ModPatch *p, const char *what, int depth) {
    const int nops = p->nops;
    char *done = (char *)calloc((size_t)nops + 1, 1);
    if (!done) return say(b->why, b->cap, "out of memory");
    Byml parents[CHAIN];
    const int np = chain_of(b->base, b->base_n, doc, parents, CHAIN);
    int ok = 1;
    for (int k = 0; ok && k < nops; k++) {
        if (done[k]) continue;
        const ModPatchOp *op = &p->ops[k];
        /* the first part where the file (or a parent) holds a Work reference, the op's path going on past it */
        int at = -1;
        const BymlNode *ref = NULL;
        for (int i = 1; i < op->nparts && at < 0; i++) {
            const BymlNode *n = walk_inherited(doc, parents, np, op->parts, i);
            if (is_work_gyml(n)) at = i, ref = n;
            else if (!n || (n->type != BYML_DICT && n->type != BYML_ARRAY)) break;
        }
        if (at < 0) {
            char hold[200] = "";
            int mul = 0;
            double x = 0;
            const int rel = op->op == MOD_PATCH_SET && mod_patch_relative(op->value, &mul, &x);
            /* (an add into a list of the file's root that only a parent has, as an AnimationParam's AnimationResources:
               the parent's list copied into the file first, so the add goes into the whole list) */
            if (op->op == MOD_PATCH_ADD && op->nparts == 2 && doc->root && doc->root->type == BYML_DICT &&
                !walk(doc->root, op->parts, 1)) {
                const BymlNode *inh = walk_inherited(doc, parents, np, op->parts, 1);
                BymlNode *c = inh && inh->type == BYML_ARRAY ? byml_copy(inh) : NULL;
                if (c && !byml_insert(doc->root, -1, op->parts[0], 0, c)) byml_node_free(c);
            }
            if (rel ? !apply_relative(doc, parents, np, op, mul, x, hold, sizeof hold) : !apply_one(doc, p, *op, hold, sizeof hold))
                ok = say(b->why, b->cap, "%s's change %s: %s", what, op->path, hold);
            done[k] = 1;
            continue;
        }
        if (depth >= FOLLOW_DEPTH) {
            ok = say(b->why, b->cap, "%s's change %s goes through more than %d files", what, op->path, FOLLOW_DEPTH);
            break;
        }
        /* every op through the same file, made one patch of that file */
        char target[300], m[300], copy[400], work[420];
        snprintf(target, sizeof target, "%s", ref->str);
        if (!work_member(target, m, sizeof m) || !renamed(m, b->name, copy, sizeof copy) || !member_work(copy, work, sizeof work)) {
            ok = say(b->why, b->cap, "%s's change %s: %.200s is no file name this copies", what, op->path, target);
            break;
        }
        Byml sub;
        const int prior = put_index(b, copy);   /* (changed already, through another path) */
        const char *rwhy = NULL;
        if (!(prior >= 0 ? byml_read(b->puts[prior].data, b->puts[prior].size, &sub, &rwhy) : member(b->base, b->base_n, m, &sub))) {
            ok = say(b->why, b->cap, "%s's change %s: %s (which %s names) is not in the pack", what, op->path, m,
                     op->parts[at - 1]);
            break;
        }
        ModPatch inner = *p;
        ModPatchOp *ops = (ModPatchOp *)calloc((size_t)nops, sizeof *ops);
        if (!ops) {
            byml_free(&sub);
            ok = say(b->why, b->cap, "out of memory");
            break;
        }
        int ni = 0;
        for (int j = k; j < nops; j++) {
            const ModPatchOp *o = &p->ops[j];
            if (done[j] || o->nparts <= at) continue;
            const BymlNode *n = walk_inherited(doc, parents, np, o->parts, at);
            if (!is_work_gyml(n) || strcmp(n->str, target)) continue;
            ops[ni] = *o;
            ops[ni].parts = o->parts + at, ops[ni].nparts = o->nparts - at;
            ni++;
            done[j] = 2;   /* (its reference set below) */
        }
        inner.ops = ops, inner.nops = ni;
        char w[300];
        snprintf(w, sizeof w, "%s", m);
        ok = patch_doc(b, &sub, &inner, w, depth + 1);
        free(ops);
        if (ok && prior >= 0) {   /* (the earlier copy replaced) */
            size_t sn = 0;
            uint8_t *bytes = byml_write(&sub, &sn);
            if (!bytes) ok = say(b->why, b->cap, "%s would be too large", copy);
            else free(b->made[prior]), b->made[prior] = bytes, b->puts[prior].data = bytes, b->puts[prior].size = sn;
        } else if (ok) {
            ok = put_doc(b, copy, &sub);
        }
        byml_free(&sub);
        /* doc's references (each op's path up to the reference) name the copy */
        for (int j = k; ok && j < nops; j++) {
            if (done[j] != 2) continue;
            done[j] = 1;
            char **parts = p->ops[j].parts;
            BymlNode *n = walk(doc->root, parts, at);
            if (n && n->type == BYML_STRING) {
                if (!strcmp(n->str, work)) continue;
                char *s = strdup(work);
                if (!s) ok = say(b->why, b->cap, "out of memory");
                else free(n->str), n->str = s, n->len = strlen(s);
                continue;
            }
            /* the reference is a parent's: added to the copy, in the dictionary that holds it */
            BymlNode *holder = walk(doc->root, parts, at - 1);
            BymlNode *sn = string_node(work);
            if (!holder || holder->type != BYML_DICT || !sn || !byml_insert(holder, -1, parts[at - 1], 0, sn)) {
                byml_node_free(sn);
                ok = say(b->why, b->cap, "%s's change %s: its reference %s cannot be set in the copy", what, p->ops[j].path,
                         parts[at - 1]);
            }
        }
    }
    for (int q = 0; q < np; q++) byml_free(&parents[q]);
    free(done);
    return ok;
}

/* ---- removals: what the actor's own behaviour trees name */
/* 1 when word stands in s as CamelCase words do ("Liftable" in "QueryLiftableIsBindState") */
static int word_in(const char *s, const char *word) {
    const size_t wl = strlen(word);
    if (wl < 3) return 0;   /* (two letters, AS, say too little) */
    for (const char *p = strstr(s, word); p; p = strstr(p + 1, word)) {
        const int start = p == s || (p[-1] >= 'a' && p[-1] <= 'z') || p[-1] == '_' || (p[-1] >= '0' && p[-1] <= '9');
        const char e = p[wl];
        const int end = !e || (e >= 'A' && e <= 'Z') || e == '_';
        if (start && end) return 1;
    }
    return 0;
}
typedef struct { const char *word; char node[120]; char file[200]; } Uses;
static void tree_names(const char *name, const uint8_t *data, size_t size, void *ctx) {
    Uses *u = (Uses *)ctx;
    if (u->node[0] || strlen(name) < 5 || strcmp(name + strlen(name) - 5, ".ainb")) return;
    ModAinb *a = mod_ainb_read(data, size, NULL, 0);
    for (int i = 0; a && i < mod_ainb_node_count(a) && !u->node[0]; i++) {
        const char *nn = mod_ainb_node_name(a, i);
        if (nn && word_in(nn, u->word)) snprintf(u->node, sizeof u->node, "%s", nn), snprintf(u->file, sizeof u->file, "%s", name);
    }
    mod_ainb_free(a);
}
/* the component word of a reference: "LiftableRef" Liftable, "ModelInfoRef" ModelInfo, "CppExecutorParam" CppExecutor */
static void word_of(const char *ref, char *out, size_t cap) {
    size_t n = strlen(ref);
    if (n > 3 && !strcmp(ref + n - 3, "Ref")) n -= 3;
    if (n > 5 && !strncmp(ref + n - 5, "Param", 5)) n -= 5;
    snprintf(out, cap, "%.*s", (int)n, ref);
}

int mod_content_tree_uses(const uint8_t *pack, size_t n, const char *ref, char *node, size_t node_cap, char *file, size_t file_cap) {
    char word[80];
    word_of(ref, word, sizeof word);
    Uses u = {word, "", ""};
    restbl_sarc_each(pack, n, tree_names, &u);
    if (node) snprintf(node, node_cap, "%s", u.node);
    if (file) snprintf(file, file_cap, "%s", u.file);
    return u.node[0] != 0;
}

/* ---- the files a component copied from another actor's pack needs: it, its parents and the files it names, each one the
   new pack lacks */
static int copy_needs(Build *b, const uint8_t *donor, size_t dn, const char *m, int depth) {
    const uint8_t *d;
    size_t sz;
    if (put_index(b, m) >= 0 || raw_member(b->base, b->base_n, m, &d, &sz)) return 1;   /* (there already) */
    if (!raw_member(donor, dn, m, &d, &sz)) return say(b->why, b->cap, "%s is not in the pack it is copied from", m);
    uint8_t *bytes = (uint8_t *)malloc(sz ? sz : 1);
    if (!bytes) return say(b->why, b->cap, "out of memory");
    memcpy(bytes, d, sz);
    if (!put_file(b, m, bytes, sz)) return 0;
    if (depth >= 8 || sz < 2 || (memcmp(d, "YB", 2) && memcmp(d, "BY", 2))) return 1;
    Byml doc;
    const char *rwhy = NULL;
    if (!byml_read(d, sz, &doc, &rwhy)) return 1;
    /* every Work .gyml string of it (its parent among them) that the donor has */
    int ok = 1;
    const BymlNode *stack[512];
    int sp = 0;
    stack[sp++] = doc.root;
    while (ok && sp) {
        const BymlNode *n = stack[--sp];
        if (!n) continue;
        if (n->type == BYML_DICT || n->type == BYML_ARRAY || n->type == BYML_HASH32 || n->type == BYML_HASH64) {
            for (int i = 0; i < n->n && sp < 512; i++) stack[sp++] = n->items[i];
        } else if (is_work_gyml(n)) {
            char sub[300];
            const uint8_t *x;
            size_t xs;
            if (work_member(n->str, sub, sizeof sub) && raw_member(donor, dn, sub, &x, &xs)) ok = copy_needs(b, donor, dn, sub, depth + 1);
        }
    }
    byml_free(&doc);
    return ok;
}

int mod_content_pack(const uint8_t *base, size_t base_n, const char *spec_text, size_t spec_n, ModContentRead *read, void *ctx,
                     uint8_t **out, size_t *out_n, char *why, size_t why_cap) {
    *out = NULL, *out_n = 0;
    Spec *s = (Spec *)calloc(1, sizeof *s);
    Build *b = (Build *)calloc(1, sizeof *b);
    if (!s || !b) return free(s), free(b), say(why, why_cap, "out of memory");
    if (!read_spec(spec_text, spec_n, s)) return free(s), free(b), say(why, why_cap, "not a pack spec");
    b->base = base, b->base_n = base_n, b->name = s->name, b->why = why, b->cap = why_cap;
    char from_param[300], new_param[300];
    snprintf(from_param, sizeof from_param, "Actor/%s.engine__actor__ActorParam.bgyml", s->from);
    snprintf(new_param, sizeof new_param, "Actor/%s.engine__actor__ActorParam.bgyml", s->name);
    Byml src;
    if (!member(base, base_n, from_param, &src)) {
        free(s), free(b);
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
    if (!ok) byml_node_free(pn), say(why, why_cap, "out of memory");
    for (int i = 0; ok && i < s->n; i++) {
        const Line *l = &s->line[i];
        char from_member[300] = "", ref[90] = "", value[420] = "";
        if (l->kind == L_TREE) continue;   /* (below) */
        if (l->kind == L_COMPONENT || l->kind == L_REMOVE) {
            if (!resolve_ref(base, base_n, s->from, l->ref, from_member, sizeof from_member, ref, sizeof ref) || !from_member[0]) {
                ok = say(why, why_cap, "%s has no component %s (in its parameters or its parents')", s->from, l->ref);
                break;
            }
        }
        if (l->kind == L_REMOVE) {
            char node[120], file[200];
            if (mod_content_tree_uses(base, base_n, ref, node, sizeof node, file, sizeof file)) {
                ok = say(why, why_cap, "%s's component %s cannot be taken away: its behaviour (%s) has the node %s, which "
                         "uses it", s->from, ref, file, node);
                break;
            }
            value[0] = 0;   /* (the game's own way: "" takes a parent's component away) */
        } else if (l->kind == L_ADD_FILE) {
            const uint8_t *d;
            size_t sz;
            if (!raw_member(base, base_n, l->arg, &d, &sz)) {
                ok = say(why, why_cap, "%s's pack has no %s for %s (copy one from another actor: \"from\")", s->from, l->arg, l->ref);
                break;
            }
            snprintf(ref, sizeof ref, "%s", l->ref);
            snprintf(value, sizeof value, "?%s", l->arg);
        } else if (l->kind == L_ADD_FROM) {
            size_t dn = 0;
            char rel[320], used[90];
            snprintf(rel, sizeof rel, "pack:%s", l->arg);
            uint8_t *donor = (uint8_t *)read(rel, &dn, ctx);
            if (!donor) {
                ok = say(why, why_cap, "%s (whose %s is copied) has no pack this can read", l->arg, l->ref);
                break;
            }
            if (!resolve_ref(donor, dn, l->arg, l->ref, from_member, sizeof from_member, used, sizeof used) || !from_member[0]) {
                free(donor);
                ok = say(why, why_cap, "%s has no component %s to copy", l->arg, l->ref);
                break;
            }
            ok = copy_needs(b, donor, dn, from_member, 0);
            free(donor);
            if (!ok) break;
            snprintf(ref, sizeof ref, "%s", used);
            snprintf(value, sizeof value, "?%s", from_member);
        } else {   /* L_COMPONENT: the copied file, changed, under the new name */
            Byml comp;
            if (!member(base, base_n, from_member, &comp)) {
                ok = say(why, why_cap, "%s's component %s (%s) is not in its pack", s->from, ref, from_member);
                break;
            }
            size_t tn = 0;
            char *text = read(l->arg, &tn, ctx), pwhy[256];
            ModPatch p;
            if (!text || !mod_patch_parse(text, tn, &p, pwhy, sizeof pwhy)) {
                ok = say(why, why_cap, "the changes of %s: %s", ref, text ? pwhy : "cannot be read");
                free(text);
                byml_free(&comp);
                break;
            }
            free(text);
            ok = patch_doc(b, &comp, &p, ref, 0);
            mod_patch_free(&p);
            char name[400];
            if (ok && !renamed(from_member, s->name, name, sizeof name))
                ok = say(why, why_cap, "%s's component %s has no type in its name", s->from, from_member);
            if (ok) ok = put_doc(b, name, &comp);
            byml_free(&comp);
            if (!ok) break;
            if (snprintf(value, sizeof value, "?%s", name) >= (int)sizeof value) {
                ok = say(why, why_cap, "%s's name is too long", name);
                break;
            }
        }
        BymlNode *rn = string_node(value);
        if (!rn || !byml_insert(comps, -1, ref, 0, rn)) {
            byml_node_free(rn);
            ok = say(why, why_cap, "the component %s is changed twice, or out of memory", ref);
            break;
        }
    }
    /* trees: each a copy of a behaviour tree of the pack, changed, as a member of its own */
    for (int i = 0; ok && i < s->n; i++) {
        const Line *l = &s->line[i];
        if (l->kind != L_TREE) continue;
        size_t tn = 0;
        char *text = read(l->arg, &tn, ctx);
        if (!text) {
            ok = say(why, why_cap, "the tree %s's changes cannot be read", l->ref);
            break;
        }
        uint8_t *made = NULL;
        size_t mn = 0, sn = 0;
        char twhy[320] = "";
        /* (a tree that adds nodes: the player's game's schema, read("schema:ainb"), what its new nodes are checked by) */
        int adds = 0;
        for (size_t q = 0; !adds && q + 5 <= tn; q++) adds = !memcmp(text + q, "\"add\"", 5);
        char *schema = adds ? read("schema:ainb", &sn, ctx) : NULL;
        ok = mod_ainb_tree(base, base_n, text, tn, schema, sn, &made, &mn, twhy, sizeof twhy);
        free(text), free(schema);
        if (!ok) {
            say(why, why_cap, "the tree %s: %s", l->ref, twhy);
            break;
        }
        ok = put_file(b, l->arg2, made, mn);
    }
    if (ok && comps->n) {
        ok = byml_insert(doc.root, -1, "Components", 0, comps);
        if (ok) comps = NULL;
    }
    byml_node_free(comps);
    if (ok) ok = put_doc(b, new_param, &doc);
    byml_free(&doc);
    if (ok) {
        const int r = restbl_sarc_put(base, base_n, b->puts, b->nputs, (size_t)256 << 20, out, out_n);
        if (r != RESTBL_MERGED) ok = say(why, why_cap, r == RESTBL_UNREADABLE ? "the copied pack is not an archive this reads"
                                                       : r == RESTBL_TOO_LARGE ? "the pack would be too large" : "nothing was put in");
        for (int i = 0; ok && i < b->nputs; i++)
            if (b->puts[i].status != RESTBL_PUT_ADDED && b->puts[i].status != RESTBL_PUT_REPLACED)
                ok = say(why, why_cap, "%s could not go into the pack (its name)", b->puts[i].name);
        if (!ok) free(*out), *out = NULL, *out_n = 0;
    }
    for (int i = 0; i < b->nputs; i++) free(b->made[i]), free(b->names[i]);
    free(s), free(b);
    return ok;
}

/* ---- an actor's component as the actor sees it (content.read.component) */
/* src's keys put into dst where dst lacks them (dictionaries, all the way down): a file over its parent */
static int merge_under(BymlNode *dst, const BymlNode *src) {
    if (!dst || !src || dst->type != BYML_DICT || src->type != BYML_DICT) return 1;
    for (int i = 0; i < src->n; i++) {
        const int at = byml_dict_find(dst, src->keys[i]);
        if (at >= 0) {
            if (!merge_under(dst->items[at], src->items[i])) return 0;
            continue;
        }
        BymlNode *c = byml_copy(src->items[i]);
        if (!c || !byml_insert(dst, -1, src->keys[i], 0, c)) return byml_node_free(c), 0;
    }
    return 1;
}

/* a file of the pack as its actor sees it: merged over its parents, "$parent" left out; NULL none */
static BymlNode *merged_member(const uint8_t *pack, size_t n, const char *m) {
    Byml doc, parents[CHAIN];
    if (!member(pack, n, m, &doc)) return NULL;
    const int np = chain_of(pack, n, &doc, parents, CHAIN);
    int ok = 1;
    for (int q = 0; q < np; q++) {
        if (ok) ok = merge_under(doc.root, parents[q].root);
        byml_free(&parents[q]);
    }
    const int at = ok && doc.root && doc.root->type == BYML_DICT ? byml_dict_find(doc.root, "$parent") : -1;
    if (at >= 0) byml_remove(doc.root, at);
    BymlNode *root = ok ? doc.root : NULL;
    if (!ok) byml_free(&doc);
    return root;
}

/* every value of node that names a file of the pack ("Work/...gyml") replaced by that file's values, depth files down */
static int inline_refs(const uint8_t *pack, size_t n, BymlNode *node, int depth) {
    if (!node || (node->type != BYML_DICT && node->type != BYML_ARRAY)) return 1;
    for (int i = 0; i < node->n; i++) {
        BymlNode *c = node->items[i];
        char m[300];
        if (depth > 0 && is_work_gyml(c) && work_member(c->str, m, sizeof m)) {
            BymlNode *sub = merged_member(pack, n, m);
            if (!sub) continue;   /* (a file the pack does not have: its name stays) */
            if (!inline_refs(pack, n, sub, depth - 1)) return byml_node_free(sub), 0;
            byml_node_free(c);
            node->items[i] = sub;
        } else if (!inline_refs(pack, n, c, depth)) {
            return 0;
        }
    }
    return 1;
}

int mod_content_component(const uint8_t *pack, size_t n, const char *actor, const char *ref, Byml *out, char *file,
                          size_t file_cap, char *why, size_t why_cap) {
    char m[300], used[90];
    memset(out, 0, sizeof *out);
    if (file && file_cap) file[0] = 0;
    if (!resolve_ref(pack, n, actor, ref, m, sizeof m, used, sizeof used)) return say(why, why_cap, "%s has no component %s", actor, ref);
    if (!m[0]) return say(why, why_cap, "%s takes its parent's %s away", actor, used);
    if (file) snprintf(file, file_cap, "%s", m);
    if (!member(pack, n, m, out)) return say(why, why_cap, "%s's %s (%s) is not in its pack", actor, used, m);
    Byml parents[CHAIN];
    const int np = chain_of(pack, n, out, parents, CHAIN);
    int ok = 1;
    for (int q = 0; q < np; q++) {
        if (ok) ok = merge_under(out->root, parents[q].root);
        byml_free(&parents[q]);
    }
    const int at = out->root && out->root->type == BYML_DICT ? byml_dict_find(out->root, "$parent") : -1;
    if (at >= 0) byml_remove(out->root, at);
    if (ok) ok = inline_refs(pack, n, out->root, 4);
    if (!ok) byml_free(out), say(why, why_cap, "out of memory");
    return ok;
}
