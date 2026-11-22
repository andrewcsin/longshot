/* host/mod_manifest.c and host/mod_resolve.c over the shared vectors, for tests/test_mod_manifest.py:

     mod_resolve_test manifest tests/mod_vectors/manifest.json   "case <n> valid" or "case <n> invalid <field>\t<why>"
     mod_resolve_test resolve tests/mod_vectors/resolve.json     "case <n> order <id@version> ..." and
                                                                 "case <n> off <id> <reason> <other or ->"

   The vectors are read with host/mod_json.c; a manifest given as an object is parsed from its own text in the file. A resolve
   case's "system" manifests are the build's system mods (assets/modding/docs/system-mods.md): installed like the rest, read by the
   reader that takes a system/ id (MOD_MANIFEST_SYSTEM), as host/modapi/loader.c reads a trusted one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod_json.h"
#include "mod_manifest.h"

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf || fread(buf, 1, (size_t)len, f) != (size_t)len) return NULL;
    fclose(f);
    buf[len] = 0;
    *n = (size_t)len;
    return buf;
}

static const char *str(const ModJson *obj, const char *key) {
    const ModJson *v = mod_json_get(obj, key);
    return v && v->type == MOD_JSON_STRING ? v->str : NULL;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    size_t len;
    char *text = slurp(argv[2], &len), why[512];
    if (!text) return 2;
    /* (a vectors file holds manifests past MOD_JSON_MEMBERS values in a container, which mod_manifest_parse must
       refuse: the file itself is read with a larger cap) */
    ModJson *root = mod_json_parse_members(text, len, 1 << 16, why, sizeof why);
    if (!root) return fprintf(stderr, "%s: %s\n", argv[2], why), 2;
    const ModJson *cases = mod_json_get(root, "cases");
    int n = 0;
    for (const ModJson *c = cases ? cases->child : NULL; c; c = c->next, n++) {
        if (!strcmp(argv[1], "manifest")) {
            const char *t = str(c, "text");
            const ModJson *obj = mod_json_get(c, "manifest");
            ModManifest m;
            const char *field = "";
            const int ok = t ? mod_manifest_parse(&m, t, strlen(t), 0, why, sizeof why, &field)
                             : mod_manifest_parse(&m, text + obj->start, obj->end - obj->start, 0, why, sizeof why, &field);
            if (ok) printf("case %d valid\n", n);
            else printf("case %d invalid %s\t%s\n", n, field, why);
            mod_manifest_free(&m);
            continue;
        }
        const ModJson *inst = mod_json_get(c, "installed"), *list = mod_json_get(c, "list"), *sys = mod_json_get(c, "system");
        const int nsys = sys && sys->type == MOD_JSON_ARRAY ? sys->count : 0, ninst = inst->count + nsys;
        ModManifest *ms = (ModManifest *)calloc((size_t)ninst + 1, sizeof *ms);
        const ModManifest **mp = (const ModManifest **)calloc((size_t)ninst + 1, sizeof *mp);
        ModListEntry *le = (ModListEntry *)calloc((size_t)list->count + 1, sizeof *le);
        int k = 0;
        for (int part = 0; part < 2; part++)
            for (const ModJson *o = part ? (nsys ? sys->child : NULL) : inst->child; o; o = o->next, k++) {
                const char *field;
                if (!mod_manifest_parse(&ms[k], text + o->start, o->end - o->start, part ? MOD_MANIFEST_SYSTEM : 0, why,
                                        sizeof why, &field))
                    printf("case %d bad-%s %d %s\n", n, part ? "system" : "installed", k, why);
                mp[k] = &ms[k];
            }
        k = 0;
        for (const ModJson *o = list->child; o; o = o->next, k++) {
            const ModJson *en = mod_json_get(o, "enabled");
            le[k].id = str(o, "id");
            le[k].enabled = !en || en->type == MOD_JSON_TRUE;
            le[k].version = str(o, "version");
        }
        ModResolveInput in;
        memset(&in, 0, sizeof in);
        in.installed = mp, in.ninstalled = ninst, in.list = le, in.nlist = list->count;
        mod_version_parse(str(c, "longshot"), &in.longshot, 0);
        sscanf(str(c, "api"), "%u.%u", &in.api_major, &in.api_minor);
        in.game_build = str(c, "game_build");
        const ModJson *feats = mod_json_get(c, "features");
        const char **fl = NULL;
        if (feats && feats->type == MOD_JSON_ARRAY) {
            fl = (const char **)calloc((size_t)feats->count + 1, sizeof *fl);
            int f = 0;
            for (const ModJson *o = feats->child; o; o = o->next) fl[f++] = o->str;
            in.features = fl, in.nfeatures = f;
        }
        ModResolveResult r;
        if (!mod_resolve(&in, &r)) return 3;
        printf("case %d order", n);
        for (int i = 0; i < r.norder; i++)
            printf(" %s@%u.%u.%u", r.order[i]->id, r.order[i]->version.major, r.order[i]->version.minor, r.order[i]->version.patch);
        printf("\n");
        for (int i = 0; i < r.noff; i++)
            printf("case %d off %s %s %s\n", n, r.off[i].id, mod_off_code(r.off[i].reason), r.off[i].other ? r.off[i].other : "-");
        mod_resolve_free(&r);
        for (int i = 0; i < ninst; i++) mod_manifest_free(&ms[i]);
        free(ms), free(mp), free(le), free(fl);
    }
    mod_json_free(root);
    free(text);
    return 0;
}
