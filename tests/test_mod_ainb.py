"""Game-free: host/mod_ainb.c, the behaviour trees' (AINB 0x408) reader, its JSON and its changes made in place
(content.tree; docs/dev/reference/behaviour-trees.md), over a made-up AINB file this test writes by the format's rules.

    python -I tests/test_mod_ainb.py [--cc gcc]
    python -I tests/test_mod_ainb.py --files DIR     (this PC only: every .ainb under DIR read, shown and changed to the
                                                      values it has, which must give the same bytes; nothing is kept)
    python -I tests/test_mod_ainb.py --files DIR --model   (each through the model writer: the same bytes)
    python -I tests/test_mod_ainb.py --romfs DIR     (this PC only: every AINB of the game's RomFS, loose and inside its
                                                      packs, through the model writer: the same bytes; skips without one)

What it checks: a file read and written with no change is the same bytes; its JSON names its nodes, parameters, inputs,
links and blackboard with their values; each kind of change (a parameter, an input's value, a blackboard default, a
child link, a new string) writes exactly the bytes it should and nothing else; what is refused (a bound parameter, an
input fed by a node, a link past the node's children, a type's wrong value, an unknown node or name) is refused with
why; and a tree's spec applied to a member of a made-up pack (mod_ainb_tree) renames and changes it. The model writer
(host/mod_ainb_model.c): the made-up file and one with every section the format has read whole and written back the same
bytes; a node appended to either moves every absolute offset after it (read back here by the format's rules); a broken
file (a count, an offset, a link entry, a pointer out of place) refused with where. Nothing here comes from the game: the
files are made of made-up names.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_mods_archives as arch  # noqa: E402  (its made-up SARC archives)

WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_ainb: FAIL: " + what)


HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_ainb.h"
#include "mod_ainb_model.h"
#include "mod_ainb_add.h"
static char *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    b[*n] = 0;
    fclose(f);
    return b;
}
static void save(const char *path, const void *b, size_t n) {
    FILE *f = fopen(path, "wb");
    fwrite(b, 1, n, f);
    fclose(f);
}
int main(int argc, char **argv) {
    char why[300];
    if (argc >= 4 && !strcmp(argv[1], "change")) {   /* change <in> <out> <op.json>...: each change in turn */
        size_t n = 0;
        char *in = load(argv[2], &n);
        ModAinb *a = mod_ainb_read((const unsigned char *)in, n, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        for (int i = 4; i < argc; i++) {
            size_t ln = 0;
            char *op = load(argv[i], &ln);
            if (!mod_ainb_change(a, op, ln, why, sizeof why)) printf("change %d refused %s\n", i - 3, why);
            else printf("change %d made\n", i - 3);
            free(op);
        }
        size_t on = 0;
        const unsigned char *o = mod_ainb_bytes(a, &on);
        save(argv[3], o, on);
        mod_ainb_free(a), free(in);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "json")) {   /* json <in> <out.json> */
        size_t n = 0, jn = 0;
        char *in = load(argv[2], &n);
        ModAinb *a = mod_ainb_read((const unsigned char *)in, n, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        char *j = mod_ainb_json(a, &jn);
        save(argv[3], j, jn);
        printf("nodes %d\n", mod_ainb_node_count(a));
        free(j), mod_ainb_free(a), free(in);
        return 0;
    }
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "tree")) {   /* tree <pack> <spec> <out> [<schema>] */
        size_t pn = 0, sn = 0, on = 0, cn = 0;
        char *pack = load(argv[2], &pn), *spec = load(argv[3], &sn), *schema = argc == 6 ? load(argv[5], &cn) : NULL;
        unsigned char *out = NULL;
        char w[600];
        if (!mod_ainb_tree((const unsigned char *)pack, pn, spec, sn, schema, cn, &out, &on, w, sizeof w)) return printf("failed %s\n", w), 0;
        save(argv[4], out, on);
        printf("made %zu\n", on);
        free(out), free(pack), free(spec), free(schema);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "schema")) {   /* schema <out> <list>: "def <category> <file>", "tree <member|-> <file>" */
        size_t ln = 0;
        char *list = load(argv[3], &ln), *line = list;
        ModAinbSchemaBuild *b = mod_ainb_schema_begin();
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            char kind[8], a[300], path[1000];
            if (sscanf(line, "%7s %299s %999s", kind, a, path) == 3) {
                size_t n = 0;
                char *d = load(path, &n);
                if (!strcmp(kind, "def")) printf("def %s %d\n", a, d && mod_ainb_schema_definitions(b, a, (const unsigned char *)d, n));
                else if (d) mod_ainb_schema_tree(b, strcmp(a, "-") ? a : NULL, (const unsigned char *)d, n);
                free(d);
            }
            line = end ? end + 1 : NULL;
        }
        int trees = 0, unread = 0;
        mod_ainb_schema_counts(b, &trees, &unread);
        size_t n = 0;
        char *text = mod_ainb_schema_end(b, "test", &n);
        save(argv[2], text, n);
        printf("schema %d %d %zu\n", trees, unread, n);
        free(text), free(list);
        return 0;
    }
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "check")) {   /* check <src> <made> <nadd> [<node,...> named] */
        size_t n = 0, mn = 0;
        char *src = load(argv[2], &n), *made = load(argv[3], &mn);
        static unsigned char touched[65536];
        for (char *p = argc == 6 ? argv[5] : NULL; p && *p; p++) {
            touched[atoi(p) & 0xFFFF] = 1;
            while (*p && *p != ',') p++;
            if (!*p) break;
        }
        char w[400];
        if (!mod_ainb_add_check((const unsigned char *)src, n, (const unsigned char *)made, mn, atoi(argv[4]), touched, 0, w, sizeof w))
            return printf("refused %s\n", w), 0;
        printf("checked\n");
        free(src), free(made);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "files")) {   /* files <list>: each file read, shown and changed to its own values */
        size_t ln = 0;
        char *list = load(argv[2], &ln), *line = list;
        int files = 0, same = 0, bad = 0;
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            char path[2048];
            snprintf(path, sizeof path, "%s", line);
            char *tab = strchr(path, '\t');
            if (tab) *tab = 0;
            size_t n = 0;
            char *in = load(path, &n);
            ModAinb *a = in ? mod_ainb_read((const unsigned char *)in, n, why, sizeof why) : NULL;
            files++;
            if (!a) {
                if (bad++ < 5) printf("refused %s: %s\n", path, in ? why : "cannot be read");
            } else {
                size_t jn = 0;
                char *j = mod_ainb_json(a, &jn);
                int ok = j != NULL;
                for (char *c = tab ? tab + 1 : NULL; ok && c && *c;) {   /* (the changes, separated by \x01) */
                    char *e = strchr(c, 1);
                    const size_t cl = e ? (size_t)(e - c) : strlen(c);
                    if (!mod_ainb_change(a, c, cl, why, sizeof why)) {
                        ok = 0;
                        if (bad < 5) printf("change refused %s: %.*s: %s\n", path, (int)cl, c, why);
                    }
                    c = e ? e + 1 : NULL;
                }
                size_t on = 0;
                const unsigned char *o = mod_ainb_bytes(a, &on);
                if (ok && on == n && !memcmp(o, in, n)) same++;
                else if (bad++ < 5) printf("differs %s\n", path);
                free(j);
            }
            mod_ainb_free(a);
            free(in);
            line = end ? end + 1 : NULL;
        }
        printf("files %d same %d bad %d\n", files, same, bad);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "model")) {   /* model <in> <out>: read whole into the model, written back */
        size_t n = 0, on = 0;
        char *in = load(argv[2], &n);
        ModAinbModel *m = mod_ainb_model_read((const unsigned char *)in, n, why, sizeof why);
        if (!m) return printf("refused %s\n", why), 0;
        unsigned char *o = mod_ainb_model_write(m, &on);
        save(argv[3], o, on);
        printf("written %zu\n", on);
        free(o), mod_ainb_model_free(m), free(in);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "grow")) {   /* grow <in> <out> <node>: a copy of the node (no links, no attachments) */
        size_t n = 0, on = 0;
        char *in = load(argv[2], &n);
        ModAinbModel *m = mod_ainb_model_read((const unsigned char *)in, n, why, sizeof why);
        if (!m) return printf("refused %s\n", why), 0;
        const ModAinbNode *t = &m->nodes[atoi(argv[4])];
        unsigned char body[MOD_AINB_BODY], rec[MOD_AINB_NODE];
        memcpy(body, t->body.p, MOD_AINB_BODY);
        memset(body + 0x90, 0, 20);
        memcpy(rec, t->rec, MOD_AINB_NODE);
        rec[4] = rec[5] = 0;   /* (no attachments) */
        const long long at = mod_ainb_model_append(m, rec, body, sizeof body, 0);
        unsigned char *o = mod_ainb_model_write(m, &on);
        save(argv[3], o, on);
        printf("grown %lld %zu\n", at, on);
        free(o), mod_ainb_model_free(m), free(in);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "models")) {   /* models <list>: each file through the model, the same bytes */
        size_t ln = 0;
        char *list = load(argv[2], &ln), *line = list;
        int files = 0, same = 0, bad = 0;
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            size_t n = 0, on = 0;
            char *in = load(line, &n);
            ModAinbModel *m = in ? mod_ainb_model_read((const unsigned char *)in, n, why, sizeof why) : NULL;
            unsigned char *o = m ? mod_ainb_model_write(m, &on) : NULL;
            files++;
            if (o && on == n && !memcmp(o, in, n)) same++;
            else if (bad++ < 5) printf("%s %s: %s\n", m ? "differs" : "refused", line, m ? "" : why);
            free(o), mod_ainb_model_free(m), free(in);
            line = end ? end + 1 : NULL;
        }
        printf("files %d same %d bad %d\n", files, same, bad);
        return 0;
    }
    return 2;
}
'''


ROMFS_HARNESS = r'''/* (--romfs: this PC only) every AINB of a RomFS, loose and inside its zstd packs, through a check */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"
#include "mod_ainb.h"
#include "mod_ainb_model.h"
#include "mod_ainb_add.h"
#include "restbl.h"
static unsigned char *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = (unsigned char *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static ZSTD_DDict *dicts[16];
static unsigned dict_ids[16];
static int ndicts;
static unsigned char *unzstd(const unsigned char *z, size_t zn, size_t *n) {
    const unsigned long long raw = ZSTD_getFrameContentSize(z, zn);
    if (raw == ZSTD_CONTENTSIZE_UNKNOWN || raw == ZSTD_CONTENTSIZE_ERROR || raw > (1ull << 30)) return NULL;
    const unsigned id = ZSTD_getDictID_fromFrame(z, zn);
    ZSTD_DDict *d = NULL;
    for (int i = 0; i < ndicts; i++)
        if (dict_ids[i] == id) d = dicts[i];
    if (id && !d) return NULL;
    unsigned char *out = (unsigned char *)malloc((size_t)raw + 1);
    ZSTD_DCtx *c = ZSTD_createDCtx();
    const size_t got = d ? ZSTD_decompress_usingDDict(c, out, (size_t)raw, z, zn, d) : ZSTD_decompressDCtx(c, out, (size_t)raw, z, zn);
    ZSTD_freeDCtx(c);
    if (ZSTD_isError(got)) return free(out), NULL;
    *n = got;
    return out;
}
static void add_dict(const char *name, const uint8_t *data, size_t size, void *ctx) {
    (void)name, (void)ctx;
    if (ndicts < 16 && size > 8) {
        dict_ids[ndicts] = ZSTD_getDictID_fromDict(data, size);
        dicts[ndicts++] = ZSTD_createDDict(data, size);
    }
}
typedef struct { int files, same, bad, made, no_command, replacement, other; } Counts;
static Counts counts;
static int mode;   /* 0: through the model; 1: the schema made; 2: nodes added to each pack's tree */
static ModAinbSchemaBuild *build;
static char *schema;
static size_t schema_n;
static char classes[4096][128];   /* (the classes a new node may be, of category AI, whose inputs all have defaults) */
static int nclasses;
static const uint8_t *pack;
static size_t pack_n;
/* each AINB through the model: the same bytes */
static void one(const char *where, const char *name, const uint8_t *data, size_t n) {
    char why[600];
    if (mode == 1) {
        mod_ainb_schema_tree(build, *name ? name : NULL, data, n);
        return;
    }
    if (mode == 2) {   /* a sequence wrapping command 0's root, before it one of the classes (each tree the next one) */
        if (!*name) return;
        counts.files++;
        const unsigned ncmd = n >= 0x10 ? (unsigned)(data[0x0C] | data[0x0D] << 8) : 0;
        if (!ncmd) {
            counts.no_command++;
            return;
        }
        char spec[1200];
        snprintf(spec, sizeof spec, "{\"tree\": 1, \"name\": \"M00000001_Test.action.root\", \"from\": \"%s\", \"add\": ["
                 "{\"id\": \"Wrap\", \"kind\": \"sequence\", \"children\": [\"Do\", {\"command\": 0}]}, "
                 "{\"id\": \"Do\", \"class\": \"%s\"}], \"patch\": [{\"op\": \"root\", \"command\": 0, \"to\": \"Wrap\"}]}",
                 name, classes[counts.files % nclasses]);
        uint8_t *out = NULL;
        size_t on = 0;
        if (mod_ainb_tree(pack, pack_n, spec, strlen(spec), schema, schema_n, &out, &on, why, sizeof why)) counts.made++;
        else if (strstr(why, "child-replacement table")) counts.replacement++;
        else if (counts.other++ < 5) printf("refused %s:%s (%s): %s\n", where, name, classes[counts.files % nclasses], why);
        free(out);
        return;
    }
    counts.files++;
    ModAinbModel *m = mod_ainb_model_read(data, n, why, sizeof why);
    size_t on = 0;
    unsigned char *o = m ? mod_ainb_model_write(m, &on) : NULL;
    if (o && on == n && !memcmp(o, data, n)) counts.same++;
    else if (counts.bad++ < 5) printf("%s %s:%s %s\n", m ? "differs" : "refused", where, name, m ? "" : why);
    free(o), mod_ainb_model_free(m);
}
static const char *pack_path;
static void member(const char *name, const uint8_t *data, size_t size, void *ctx) {
    (void)ctx;
    const size_t l = strlen(name);
    if (l > 5 && !strcmp(name + l - 5, ".ainb")) one(pack_path, name, data, size);
}
int main(int argc, char **argv) {
    /* <ZsDic.pack.zs> <list of the RomFS's .ainb, .pack.zs and .aidefn.byml.zs files> [<schema out>] */
    if (argc != 3 && argc != 4) return 2;
    size_t n = 0, dn = 0, ln = 0;
    unsigned char *z = load(argv[1], &n), *dp = z ? unzstd(z, n, &dn) : NULL;
    if (!dp || !restbl_sarc_each(dp, dn, add_dict, NULL)) return printf("no dictionaries in %s\n", argv[1]), 0;
    char *list = (char *)load(argv[2], &ln), *line = list;
    list[ln] = 0;
    int packs = 0, unread = 0;
    if (argc == 4) {   /* the schema made first (the NodeDefinition files, every tree), then nodes added to each tree */
        build = mod_ainb_schema_begin();
        for (char *l = list; *l;) {
            char *e = strchr(l, '\n');
            const size_t len = e ? (size_t)(e - l) : strlen(l);
            if (len > 15 && !memcmp(l + len - 15, ".aidefn.byml.zs", 15)) {
                char path[2048], cat[32];
                snprintf(path, sizeof path, "%.*s", (int)len, l);
                const char *nd = strstr(path, "/NodeDefinition/");
                const char *slash = nd ? nd : NULL;
                while (slash && slash > path && slash[-1] != '/') slash--;
                snprintf(cat, sizeof cat, "%.*s", nd && slash ? (int)(nd - slash) : 0, slash ? slash : "");
                size_t fn = 0, rn = 0;
                unsigned char *f = load(path, &fn), *raw = f ? unzstd(f, fn, &rn) : NULL;
                printf("definitions %s %d\n", cat, raw && mod_ainb_schema_definitions(build, cat, raw, rn));
                free(f), free(raw);
            }
            if (!e) break;
            l = e + 1;
        }
        mode = 1;
    }
    for (int pass = argc == 4 ? 0 : 1; pass < 2; pass++) {
    if (pass == 1 && argc == 4) {
        int trees = 0, bad = 0;
        mod_ainb_schema_counts(build, &trees, &bad);
        schema = mod_ainb_schema_end(build, "romfs", &schema_n);
        FILE *o = fopen(argv[3], "wb");
        if (o) fwrite(schema, 1, schema_n, o), fclose(o);
        int allowed = 0, denied = 0;
        for (const char *l = schema; l && l < schema + schema_n;) {
            const char *e = memchr(l, '\n', (size_t)(schema + schema_n - l));
            if (!e) break;
            if (!strncmp(l, "class ", 6)) allowed++;
            if (!strncmp(l, "deny ", 5)) denied++;
            if (!strncmp(l, "class AI ", 9) && l[9] != '#') {   /* (one whose every input has a default) */
                int needs = 0;
                for (const char *q = e + 1; q < schema + schema_n && (!strncmp(q, "param ", 6) || !strncmp(q, "input ", 6) ||
                                                                       !strncmp(q, "output ", 7) || !strncmp(q, "slot ", 5));) {
                    const char *qe = memchr(q, '\n', (size_t)(schema + schema_n - q));
                    if (!qe) break;
                    if (!strncmp(q, "input ", 6) && qe[-1] == '-' && qe[-2] == ' ') needs = 1;
                    q = qe + 1;
                }
                const char *nm = l + 9, *sp = memchr(nm, ' ', (size_t)(e - nm));
                if (!needs && sp && nclasses < 4096) snprintf(classes[nclasses++], sizeof classes[0], "%.*s", (int)(sp - nm), nm);
            }
            l = e + 1;
        }
        printf("schema trees %d unread %d classes %d denied %d usable %d bytes %zu\n", trees, bad, allowed, denied, nclasses, schema_n);
        if (!nclasses) return 0;
        mode = 2, packs = 0, unread = 0;
        line = list;
        for (char *q = list; q < list + ln; q++)
            if (!*q) *q = '\n';
    }
    while (line && *line) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        size_t fn = 0;
        unsigned char *f = load(line, &fn);
        const size_t l = strlen(line);
        if (f && l > 5 && !strcmp(line + l - 5, ".ainb")) one(line, "", f, fn);
        else if (f && l > 8 && !strcmp(line + l - 8, ".pack.zs")) {
            size_t pn = 0;
            unsigned char *p = unzstd(f, fn, &pn);
            pack_path = line, pack = p, pack_n = pn;
            if (p && restbl_sarc_each(p, pn, member, NULL)) packs++;
            else unread++;
            free(p);
        }
        free(f);
        if (end) *end = 0;
        line = end ? end + 1 : NULL;
    }
    }
    printf("packs %d unread %d\n", packs, unread);
    if (mode == 2) printf("trees %d made %d replacement %d no-command %d refused %d\n", counts.files, counts.made, counts.replacement,
                          counts.no_command, counts.other);
    else printf("files %d same %d bad %d\n", counts.files, counts.same, counts.bad);
    return 0;
}
'''
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]


def romfs_check(cc, tmp, romfs):
    """(this PC only) every AINB of the RomFS at romfs (loose under AI/, Logic/ and Sequence/, and inside every pack, with
    the game's zstd dictionaries of Pack/ZsDic.pack.zs) read whole into the model and written back: the same bytes. Prints
    the counts; keeps nothing (the files are read where they are)"""
    root = Path(romfs)
    zsdic = root / "Pack/ZsDic.pack.zs"
    if not zsdic.is_file():
        print("SKIP: no RomFS at %s (Pack/ZsDic.pack.zs): the --romfs check runs on a PC with the game" % romfs)
        return
    files = [p for p in sorted(root.rglob("*")) if p.is_file() and (p.name.endswith(".ainb") or p.name.endswith(".pack.zs")
             or p.name.endswith(".aidefn.byml.zs")) and p != zsdic]
    (tmp / "romfs.txt").write_text("".join(str(p) + "\n" for p in files), encoding="utf-8")
    (tmp / "romfs_harness.c").write_text(ROMFS_HARNESS, encoding="utf-8")
    exe = tmp / ("romfs_harness.exe" if WINDOWS else "romfs_harness")
    subprocess.run([cc, "-std=gnu11", "-O2", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I",
                    str(ROOT / "host"), "-I", str(ZSTD), str(tmp / "romfs_harness.c"), str(ROOT / "host/mod_ainb.c"),
                    str(ROOT / "host/mod_ainb_model.c"), str(ROOT / "host/mod_ainb_add.c"), str(ROOT / "host/byml.c"), str(ROOT / "host/mod_json.c"), str(ROOT / "host/restbl.c"),
                    *(str(ZSTD / f) for f in ZSTD_SOURCES), "-o", str(exe), "-lm"], check=True)
    r = subprocess.run([str(exe), str(zsdic), str(tmp / "romfs.txt")], capture_output=True, text=True, timeout=1800)
    print(r.stdout.strip())
    last = r.stdout.strip().splitlines()[-1].split() if r.stdout.strip() else ["?"]
    check(r.returncode == 0 and last[0] == "files" and int(last[1]) > 0 and last[1] == last[3] and last[5] == "0",
          "not every AINB of the RomFS came back the same through the model: %s%s" % (r.stdout, r.stderr))
    print("ok: %s AINB files of the RomFS (every copy) through the model writer: the same bytes" % last[1])
    # the schema made of the RomFS (C), and two new nodes added to every tree of its packs: a sequence wrapping command
    # 0's root, before it a node of each class a new node may be (the next one each tree), each tree checked as the game's
    # content stage checks it (mod_ainb_add_check)
    r = subprocess.run([str(exe), str(zsdic), str(tmp / "romfs.txt"), str(tmp / "schema.txt")], capture_output=True,
                       text=True, timeout=3600)
    print(r.stdout.strip())
    lines = r.stdout.strip().splitlines()
    last = lines[-1].split() if lines else ["?"]
    check(r.returncode == 0 and last[0] == "trees" and int(last[3]) > 0 and last[9] == "0",
          "not every tree of the RomFS took new nodes: %s%s" % (r.stdout, r.stderr))
    print("ok: %s of %s trees of the packs took a sequence and a node of a class (the others: %s with a child-replacement "
          "table, %s with no command)" % (last[3], last[1], last[5], last[7]))
    js = node_run(tmp, "romfs", root, timeout=3600)
    if js is not None:
        c = (tmp / "schema.txt").read_text(encoding="utf-8").split("\n", 2)[2]
        check(js.split("\n", 2)[2] == c, "the fake game's schema of the RomFS (lib/ainb.js) is not the host's")
        print("ok: the fake game's schema of the RomFS (lib/ainb.js, longshot-mod types --game) is the host's, byte for byte")


def murmur3(s):
    d = s.encode()
    h, c1, c2, M = 0, 0xcc9e2d51, 0x1b873593, 0xFFFFFFFF
    n = len(d) & ~3
    for i in range(0, n, 4):
        k = (int.from_bytes(d[i:i + 4], "little") * c1) & M
        k = ((k << 15) | (k >> 17)) & M
        h ^= (k * c2) & M
        h = ((((h << 13) | (h >> 19)) & M) * 5 + 0xe6546b64) & M
    k = 0
    for i, b in enumerate(d[n:]):
        k |= b << (8 * i)
    if k or len(d) & 3:
        k = (k * c1) & M
        k = ((k << 15) | (k >> 17)) & M
        h ^= (k * c2) & M
    h ^= len(d)
    h ^= h >> 16
    h = (h * 0x85ebca6b) & M
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & M
    return h ^ (h >> 16)


class Pool:
    def __init__(self):
        self.b, self.at = bytearray(), {}

    def __call__(self, s):
        if s not in self.at:
            self.at[s] = len(self.b)
            self.b += s.encode() + b"\0"
        return self.at[s]


def made_up():
    """A made-up AINB 0x408 file: a sequence (node 0) of a query node (1) and an action node (2), a float, an int bound to
    the blackboard and a string parameter, an input of its own value and one fed by node 2, a blackboard of an int and a
    float. Its layout is the format's: header, commands, nodes, blackboard, bodies, immediate, io, string pool. Returns
    (bytes, offsets of what the checks look at)"""
    S = Pool()
    S("TestTree.action.root")
    cat = S("AI")
    root = S("Root")
    names = [S(""), S("QueryTestThing"), S("OneShotTestDo")]
    bb_names = [S("Mode"), S("Fear")]
    notes = S("")
    n_nodes, n_cmd = 3, 1
    nodes_at = 0x74 + 0x18 * n_cmd
    bb_at = nodes_at + 0x3C * n_nodes
    bb_size = 0x38 + 8 * 2 + 8
    bodies = []

    def body(imm, io, children):
        """imm: 6 (first, count); io: 12 (first, count); children: [(node, label)]"""
        return imm, io, children
    bodies.append(body([(0, 0)] * 6, [(0, 0)] * 12, [(1, ""), (2, "")]))
    bodies.append(body([(0, 1), (0, 0), (0, 1), (0, 1), (0, 0), (0, 0)],
                       [(0, 1), (0, 0), (0, 0), (0, 0), (0, 1), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0)], []))
    bodies.append(body([(1, 0), (0, 0), (1, 0), (1, 0), (0, 1), (0, 0)],
                       [(1, 0), (0, 1), (0, 0), (0, 0), (1, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0)], []))
    body_at, at = [], bb_at + bb_size
    for imm, io, ch in bodies:
        body_at.append(at)
        at += 0xA4 + 4 * len(ch) + 8 * len(ch)
    imm_at = at
    imm_arrays = {0: [(S("Count"), 0x80000000 | 0, struct.pack("<i", 0))],           # int, bound to the blackboard
                  2: [(S("Speed"), 0, struct.pack("<f", 1.5))],
                  3: [(S("Label"), 0, struct.pack("<I", S("a")))],
                  4: [(S("Offset"), 0, struct.pack("<3f", 1, 2, 3))]}
    sizes = [12, 12, 12, 12, 20, 12]
    at = imm_at + 24
    imm_off = []
    for t in range(6):
        imm_off.append(at)
        at += sizes[t] * len(imm_arrays.get(t, []))
    io_at = at
    # (inputs: node 1's int "Fed" from node 2's int output 0, its float "In" its own 2.0; outputs: node 2's int "Value")
    in_int = [(S("Fed"), 2, 0, 0, struct.pack("<i", 0))]
    in_float = [(S("In"), -1, 0, 0x00800000, struct.pack("<f", 2.0))]
    out_int = [S("Value")]
    in_sizes, out_sizes = [16, 16, 16, 16, 24, 20], [4, 4, 4, 4, 4, 8]
    arrays = {0: in_int, 1: out_int, 4: in_float}
    at = io_at + 48
    io_off = []
    for j in range(12):
        io_off.append(at)
        at += (out_sizes if j & 1 else in_sizes)[j // 2] * len(arrays.get(j, []))
    # (the sections after them, empty, each where the format's order puts it: multi, resident, preconditions, modules,
    # entry strings, file hash, child replacement, the 0 word, enum resolve)
    multi_at = at
    module_at = multi_at
    tail = struct.pack("<I", 0) + struct.pack("<I", 0) + struct.pack("<II", 0x9ABC, 0) + struct.pack("<HHhh", 0, 0, -1, -1) + \
        bytes(4) + struct.pack("<I", 0)
    action_at, hash_at, repl_at, x6c_at, enum_at = module_at + 4, module_at + 8, module_at + 16, module_at + 24, module_at + 28
    pool_at = module_at + len(tail)
    out = bytearray()
    hdr = bytearray(0x74)
    struct.pack_into("<4sII", hdr, 0, b"AIB ", 0x408, 0)
    struct.pack_into("<IIIII", hdr, 0x0C, n_cmd, n_nodes, 1, 0, 0)
    struct.pack_into("<II", hdr, 0x20, bb_at, pool_at)
    struct.pack_into("<IIIIIII", hdr, 0x28, enum_at, imm_at, multi_at, io_at, multi_at, imm_at, imm_at)
    struct.pack_into("<IIIII", hdr, 0x44, 0, repl_at, multi_at, multi_at, 0)
    struct.pack_into("<IIIIIII", hdr, 0x58, 0, module_at, cat, 0, action_at, x6c_at, hash_at)
    out += hdr
    out += struct.pack("<I16sHH", root, b"\x11" * 16, 0, 0)
    for i in range(n_nodes):
        typ = 2 if i == 0 else 0
        nm = names[i]
        h = 0 if i == 0 else murmur3(["", "QueryTestThing", "OneShotTestDo"][i])
        out += struct.pack("<HHHBBIIII", typ, i, 0, 1 if i == 1 else 0, 0, nm, h, 0, body_at[i]) + bytes(0x14) + bytes([i]) * 16
    # blackboard: slots string, int, -, float, bool, vec3, pointer: (count, first, value offset, 0)
    slots = [(0, 0, 0), (1, 0, 0), (0, 1, 4), (1, 1, 4), (0, 2, 8), (0, 2, 8), (0, 2, 8)]
    for c, f, v in slots:
        out += struct.pack("<HHHH", c, f, v, 0)
    out += struct.pack("<II", bb_names[0] | (2 << 22), notes) + struct.pack("<II", bb_names[1] | (2 << 22), notes)
    bb_values = len(out)
    out += struct.pack("<i", 3) + struct.pack("<f", 0.5)
    check(len(out) == bb_at + bb_size, "the made-up blackboard's size")
    link_entries = {}
    for i, (imm, io, ch) in enumerate(bodies):
        check(len(out) == body_at[i], "the made-up bodies' place")
        b = bytearray()
        for f, c in imm:
            b += struct.pack("<II", f, c)
        for f, c in io:
            b += struct.pack("<II", f, c)
        groups = bytearray(20)
        if ch:
            groups[4], groups[5] = len(ch), 0
        b += groups
        entries_at = body_at[i] + 0xA4 + 4 * len(ch)
        for k in range(len(ch)):
            b += struct.pack("<I", entries_at + 8 * k)
        for k, (node, label) in enumerate(ch):
            link_entries[(i, k)] = entries_at + 8 * k
            b += struct.pack("<II", node, S(label))
        out += b
    imm_entry = {}
    out += b"".join(struct.pack("<I", o) for o in imm_off)
    for t in range(6):
        for k, (nm, flags, val) in enumerate(imm_arrays.get(t, [])):
            imm_entry[(t, k)] = len(out)
            out += struct.pack("<II", nm, flags) + val
    check(len(out) == io_at, "the made-up immediate section's size")
    out += b"".join(struct.pack("<I", o) for o in io_off)
    io_entry = {}
    for j in range(12):
        for k, e in enumerate(arrays.get(j, [])):
            io_entry[(j, k)] = len(out)
            if j & 1:
                out += struct.pack("<I", e)
            else:
                nm, src, srcp, flags, val = e
                out += struct.pack("<IhhI", nm, src, srcp, flags) + val
    check(len(out) == multi_at, "the made-up io section's size")
    out += tail
    out += S.b
    return bytes(out), {"bb_values": bb_values, "links": link_entries, "imm": imm_entry, "io": io_entry, "pool": pool_at}


def made_up_full():
    """A made-up AINB 0x408 file with every section the format has, each in the format's order: four nodes (a sequence of
    a query node and an action node, with a resident update to a fourth), an attachment with its body, a precondition, a
    multi input, an expression blob, a module, an entry string, a child replacement and a file hash. Returns (bytes,
    {section: offset}) for the checks"""
    S = Pool()
    S("TestFull.action.root")
    cat = S("AI")
    nm = [S(""), S("QueryFullThing"), S("OneShotFullDo"), S("ExecuteFullWait")]
    hashes = [0] + [murmur3(x) for x in ("QueryFullThing", "OneShotFullDo", "ExecuteFullWait")]
    types, flags = [2, 0, 0, 0], [0, 1, 0, 0]
    # bodies: (imm pairs, io pairs, link groups {type: [entry bytes]})
    zero6, zero12 = [(0, 0)] * 6, [(0, 0)] * 12
    io2 = list(zero12)
    io2[1] = (0, 1)    # node 2's int output "Value"
    io2[4] = (0, 1)    # node 2's float input "In" (a multi input)
    imm1 = list(zero6)
    imm1[0] = (0, 1)   # node 1's int "Count"
    links = [{2: [struct.pack("<II", 1, S("")), struct.pack("<II", 2, S(""))], 3: [struct.pack("<II", 3, 0)]}, {}, {}, {}]
    bodies = [(zero6, zero12), (imm1, zero12), (zero6, io2), (zero6, zero12)]
    natt = [0, 1, 0, 0]
    q = [(0, 0), (0, 1), (0, 0), (0, 0)]
    n_nodes, n_cmd = 4, 1
    at = {}
    at["nodes"] = 0x74 + 0x18 * n_cmd
    at["bb"] = at["nodes"] + 0x3C * n_nodes
    bb = bytearray()
    for c, f, v in [(0, 0, 0), (1, 0, 0), (0, 1, 4), (0, 1, 4), (0, 1, 4), (0, 1, 4), (0, 1, 4)]:
        bb += struct.pack("<HHHH", c, f, v, 0)
    bb += struct.pack("<II", S("Mode") | (2 << 22), S("")) + struct.pack("<i", 7)
    body_bytes, body_at, cur = [], [], at["bb"] + len(bb)
    for i, (imm, io) in enumerate(bodies):
        b = bytearray()
        for f, c in imm + io:
            b += struct.pack("<II", f, c)
        groups, ents = bytearray(20), []
        first = 0
        for lt in range(10):
            e = links[i].get(lt, [])
            groups[2 * lt], groups[2 * lt + 1] = len(e), first
            first += len(e)
            ents += e
        b += groups
        tab = cur + 0xA4 + 4 * len(ents)
        offs = []
        for e in ents:
            offs.append(tab)
            tab += len(e)
        b += b"".join(struct.pack("<I", o) for o in offs) + b"".join(ents)
        body_at.append(cur)
        body_bytes.append(bytes(b))
        cur += len(b)
    at["attidx"] = cur
    attidx = struct.pack("<I", 0)
    at["attach"] = at["attidx"] + len(attidx)
    att_body = bytes([1, 0, 0, 0]) + bytes(48) + bytes(range(48))
    attach = struct.pack("<IIHHI", S("TestAttachment"), at["attach"] + 16, 0, 0, murmur3("TestAttachment")) + att_body
    at["imm"] = at["attach"] + len(attach)
    imm_arrays = [struct.pack("<III", S("Count"), 0, 5), b"", b"", b"", b"", b""]
    t, imm = at["imm"] + 24, bytearray()
    tab = bytearray()
    for a in imm_arrays:
        tab += struct.pack("<I", t)
        t += len(a)
    imm = bytes(tab) + b"".join(imm_arrays)
    at["io"] = at["imm"] + len(imm)
    io_arrays = [b""] * 12
    io_arrays[1] = struct.pack("<I", S("Value"))
    io_arrays[4] = struct.pack("<IhhIf", S("In"), -100, 1, 0, 0.0)
    t, tab = at["io"] + 48, bytearray()
    for a in io_arrays:
        tab += struct.pack("<I", t)
        t += len(a)
    io = bytes(tab) + b"".join(io_arrays)
    at["multi"] = at["io"] + len(io)
    multi = struct.pack("<hhI", 1, 0, 0)
    at["resident"] = at["multi"] + len(multi)
    resident = struct.pack("<II", at["resident"] + 4, 0x80000000 | 1)
    at["query"] = at["resident"] + len(resident)
    query = struct.pack("<HH", 0, 0)
    at["exb"] = at["query"] + len(query)
    exb = b"EXB " + struct.pack("<I", 3) + bytes(range(8))
    at["module"] = at["exb"] + len(exb)
    module = struct.pack("<IIII", 1, S("TestModule.module"), cat, 1)
    at["action"] = at["module"] + len(module)
    action = struct.pack("<IIII", 1, 0, S("Main"), S("Wait"))
    at["hash"] = at["action"] + len(action)
    fhash = struct.pack("<II", 0x12345678, 0)
    at["repl"] = at["hash"] + len(fhash)
    repl = struct.pack("<HHhh", 0, 1, 3, -1) + struct.pack("<BBHHH", 0, 0, 0, 1, 0)
    at["x6c"] = at["repl"] + len(repl)
    x6c = bytes(4)
    at["enum"] = at["x6c"] + len(x6c)
    enum = bytes(4)
    at["pool"] = at["enum"] + len(enum)
    hdr = bytearray(0x74)
    struct.pack_into("<4sII", hdr, 0, b"AIB ", 0x408, 0)
    words = {0x0C: n_cmd, 0x10: n_nodes, 0x14: 1, 0x18: 1, 0x1C: 0, 0x20: at["bb"], 0x24: at["pool"], 0x28: at["enum"],
             0x2C: at["imm"], 0x30: at["resident"], 0x34: at["io"], 0x38: at["multi"], 0x3C: at["attach"],
             0x40: at["attidx"], 0x44: at["exb"], 0x48: at["repl"], 0x4C: at["query"], 0x50: at["resident"],
             0x5C: at["module"], 0x60: cat, 0x64: 0, 0x68: at["action"], 0x6C: at["x6c"], 0x70: at["hash"]}
    for o, v in words.items():
        struct.pack_into("<I", hdr, o, v)
    out = bytearray(hdr)
    out += struct.pack("<I16sHH", S("Root"), b"\x22" * 16, 0, 0)
    att0 = 0
    for i in range(n_nodes):
        out += struct.pack("<HHHBBIIIIHHHHIHHI", types[i], i, natt[i], flags[i], 0, nm[i], hashes[i], 0, body_at[i], 0, 0, 0,
                           0, att0, q[i][0], q[i][1], 0) + bytes([0x40 + i]) * 16
        att0 += natt[i]
    out += bb
    for b in body_bytes:
        out += b
    out += attidx + attach + imm + io + multi + resident + query + exb + module + action + fhash + repl + x6c + enum
    check(len(out) == at["pool"], "the made-up full file's layout")
    out += S.b
    return bytes(out), at


SECTIONS = {0x20: "bb", 0x24: "pool", 0x28: "enum", 0x2C: "imm", 0x30: "resident", 0x34: "io", 0x38: "multi",
            0x3C: "attach", 0x40: "attidx", 0x44: "exb", 0x48: "repl", 0x4C: "query", 0x50: "x50", 0x5C: "module",
            0x68: "action", 0x6C: "x6c", 0x70: "hash"}


def grown_check(old, new, node, what):
    """new is old with a copy of node (its links and attachments left out) appended: every section after the nodes moved by one node record
    (the blackboard) or by a record and a body (the rest), every absolute offset (the header's, the bodies' and their link
    entries', the immediate and io tables', the attachments' bodies', the resident pointers) moved with it, and every byte
    else the same. Read here by the format's rules, not by the writer"""
    u = lambda b, o: struct.unpack_from("<I", b, o)[0]
    n_old, n_cmd = u(old, 0x10), u(old, 0x0C)
    check(u(new, 0x10) == n_old + 1, what + ": the node count")
    flags = old[0x74 + 0x18 * n_cmd + 0x3C * node + 6]
    check(u(new, 0x14) == u(old, 0x14) + (flags & 1), what + ": the query count")
    d1, d2 = 0x3C, 0x3C + 0xA4
    for o, name in SECTIONS.items():
        if name == "exb" and not u(old, o):
            check(not u(new, o), what + ": no expressions")
            continue
        check(u(new, o) == u(old, o) + (d1 if name == "bb" else d2), "%s: the header's %s offset (+0x%X)" % (what, name, o))
    nodes = 0x74 + 0x18 * n_cmd
    check(new[:0x20] == old[:0x08] + new[0x08:0x20] and new[0x74:nodes] == old[0x74:nodes], what + ": the header's start, commands")
    for i in range(n_old):
        a, b = old[nodes + 0x3C * i:nodes + 0x3C * (i + 1)], new[nodes + 0x3C * i:nodes + 0x3C * (i + 1)]
        check(a[:0x14] == b[:0x14] and a[0x18:] == b[0x18:] and u(b, 0x14) == u(a, 0x14) + d1, what + ": node %d's record" % i)
        st, nst = u(a, 0x14), u(b, 0x14)
        tot = sum(old[st + 0x90 + 2 * t] for t in range(10))
        check(new[nst:nst + 0xA4] == old[st:st + 0xA4], what + ": node %d's body" % i)
        for k in range(tot):
            check(u(new, nst + 0xA4 + 4 * k) == u(old, st + 0xA4 + 4 * k) + d1, what + ": node %d's link %d offset" % (i, k))
    rec = new[nodes + 0x3C * n_old:nodes + 0x3C * (n_old + 1)]
    check(struct.unpack_from("<H", rec, 2)[0] == n_old and sum(new[u(rec, 0x14) + 0x90 + 2 * t] for t in range(10)) == 0,
          what + ": the appended node's index and links")
    tail_old, tail_new = u(old, 0x40), u(new, 0x40)   # (the attachment index on: all of it moved by d2)
    t2 = bytearray(new[tail_new:])
    fix = lambda o: struct.pack_into("<I", t2, o - tail_new, u(new, o) - d2)
    for k in range(u(old, 0x18)):
        fix(u(new, 0x3C) + 16 * k + 4)
    for k in range(6):
        fix(u(new, 0x2C) + 4 * k)
    for k in range(12):
        fix(u(new, 0x34) + 4 * k)
    nres = sum(old[u(old, nodes + 0x3C * i + 0x14) + 0x96] for i in range(n_old))
    for k in range(nres):
        fix(u(new, 0x30) + 4 * k)
    check(bytes(t2) == old[tail_old:], what + ": the sections after the bodies, their offsets aside")


def model_checks(h):
    for name, (data, _) in (("the made-up file", made_up()), ("the made-up file with every section", made_up_full())):
        d = h.tmp / ("m%d" % len(data))
        d.mkdir()
        (d / "in.ainb").write_bytes(data)
        said = h.run("model", d / "in.ainb", d / "out.ainb")
        check(said.startswith("written") and (d / "out.ainb").read_bytes() == data,
              "%s through the model is not the same bytes: %s" % (name, said))
        for node in range(struct.unpack_from("<I", data, 0x10)[0]):
            said = h.run("grow", d / "in.ainb", d / "grown.ainb", node)
            check(said.startswith("grown"), "%s: node %d appended: %s" % (name, node, said))
            grown_check(data, (d / "grown.ainb").read_bytes(), node, "%s, node %d appended" % (name, node))
            said = h.run("model", d / "grown.ainb", d / "again.ainb")
            check(said.startswith("written") and (d / "again.ainb").read_bytes() == (d / "grown.ainb").read_bytes(), "%s grown, read again: %s" % (name, said))
    data, at = made_up_full()
    u = lambda o: struct.unpack_from("<I", data, o)[0]
    nodes = 0x74 + 0x18
    for edit, want in (
            (lambda b: struct.pack_into("<I", b, 0x14, 2), "query count"),
            (lambda b: struct.pack_into("<I", b, 0x50, u(0x50) + 4), "+0x50"),
            (lambda b: struct.pack_into("<H", b, nodes + 0x3C + 2, 7), "index is not its place"),
            (lambda b: struct.pack_into("<I", b, u(nodes + 0x14) + 0xA4, u(u(nodes + 0x14) + 0xA4) + 4), "link entries"),
            (lambda b: struct.pack_into("<I", b, at["resident"], at["pool"]), "resident pointer"),
            (lambda b: struct.pack_into("<I", b, 0x38, u(0x38) + 4), "io array"),
            (lambda b: struct.pack_into("<I", b, at["module"], 2), ""),
            (lambda b: struct.pack_into("<I", b, at["attach"] + 4, at["attach"] + 8), "attachment"),
            (lambda b: b.__setitem__(slice(4, 8), struct.pack("<I", 0x407)), "not an AINB 0x408")):
        b = bytearray(data)
        edit(b)
        d = h.tmp / ("bad%d" % h.n)
        h.n += 1
        d.mkdir()
        (d / "in.ainb").write_bytes(bytes(b))
        said = h.run("model", d / "in.ainb", d / "out.ainb")
        check(said.startswith("refused") and want in said, "a broken file (%s) not refused as such: %s" % (want, said))
    print("ok: the model writer: two made-up files (one with every section) read and written back the same bytes, a node "
          "appended to each moving every offset after it; broken files refused with where")


# ---- trees built for the add checks (and their read back), by the format's rules
TYPES = ["int", "bool", "float", "string", "vec3", "ptr"]
IMM_SIZE, IN_SIZE, OUT_SIZE = [12, 12, 12, 12, 20, 12], [16, 16, 16, 16, 24, 20], [4, 4, 4, 4, 4, 8]


def value_bytes(t, v, S):
    if t == "int":
        return struct.pack("<i", v)
    if t == "bool":
        return struct.pack("<I", 1 if v else 0)
    if t == "float":
        return struct.pack("<f", v)
    if t == "string":
        return struct.pack("<I", S(v))
    if t == "vec3":
        return struct.pack("<3f", *v)
    raise ValueError(t)


def build_tree(file_name, nodes, roots, cat="AI"):
    """An AINB 0x408 file in the format's layout, every optional section empty. nodes: [{type, name, flags, imm: [(type,
    name, value, flags)], ins: [(type, name, src, value, flags)] (a "ptr" input's value its class), outs: [(type, name)
    ("ptr", name, class)], links: {link type: [entry bytes, or ("C", node, label), ("S32", node, case), ("F", node,
    weight)]}}]; roots: the commands' root nodes"""
    S = Pool()
    S(file_name)
    cat_off = S(cat)
    imm = [bytearray() for _ in range(6)]
    io = [bytearray() for _ in range(12)]
    pairs = []
    for n in nodes:
        pi = []
        for t in range(6):
            first = len(imm[t]) // IMM_SIZE[t]
            mine = [e for e in n.get("imm", []) if e[0] == TYPES[t]]
            for (_, name, v, fl) in mine:
                imm[t] += struct.pack("<II", S(name), fl) + value_bytes(TYPES[t], v, S) if t != 5 else b""
            pi.append((first, len(mine)))
        for t in range(6):
            for out in (0, 1):
                j = 2 * t + out
                sz = OUT_SIZE[t] if out else IN_SIZE[t]
                first = len(io[j]) // sz
                mine = [e for e in (n.get("outs", []) if out else n.get("ins", [])) if e[0] == TYPES[t]]
                for e in mine:
                    if out:
                        io[j] += struct.pack("<I", S(e[1])) + (struct.pack("<I", S(e[2])) if t == 5 else b"")
                    elif t == 5:
                        io[j] += struct.pack("<IIhhII", S(e[1]), S(e[3]), e[2], 0, e[4], 0)
                    else:
                        io[j] += struct.pack("<IhhI", S(e[1]), e[2], 0, e[4]) + value_bytes(TYPES[t], e[3], S)
                pi.append((first, len(mine)))
        pairs.append(pi)
    nodes_at = 0x74 + 0x18 * len(roots)
    bb_at = nodes_at + 0x3C * len(nodes)
    bb = bytes(0x38)
    bodies, at = [], bb_at + len(bb)
    for i, n in enumerate(nodes):
        b = bytearray()
        for f, c in pairs[i]:
            b += struct.pack("<II", f, c)
        groups, ents, first = bytearray(20), [], 0
        for lt in range(10):
            e = [x if isinstance(x, bytes) else struct.pack("<II", x[1], S(x[2])) if x[0] == "C" else
                 struct.pack("<IIIi", x[1], S(""), 0, x[2]) if x[0] == "S32" else struct.pack("<IIIf", x[1], S(""), 0, x[2])
                 for x in n.get("links", {}).get(lt, [])]
            groups[2 * lt], groups[2 * lt + 1] = len(e), first
            first += len(e)
            ents += e
        b += groups
        tab = at + 0xA4 + 4 * len(ents)
        for e in ents:
            b += struct.pack("<I", tab)
            tab += len(e)
        b += b"".join(ents)
        bodies.append((at, bytes(b)))
        at += len(b)
    imm_at = at
    io_at = imm_at + 24 + sum(map(len, imm))
    multi_at = io_at + 48 + sum(map(len, io))
    tail = struct.pack("<I", 0) + struct.pack("<I", 0) + struct.pack("<II", 0x5555, 0) + struct.pack("<HHhh", 0, 0, -1, -1) + \
        bytes(4) + struct.pack("<I", 0)
    module_at = multi_at
    action_at, hash_at, repl_at, x6c_at, enum_at = module_at + 4, module_at + 8, module_at + 16, module_at + 24, module_at + 28
    pool_at = module_at + len(tail)
    hdr = bytearray(0x74)
    struct.pack_into("<4sII", hdr, 0, b"AIB ", 0x408, 0)
    struct.pack_into("<IIIII", hdr, 0x0C, len(roots), len(nodes), sum(n.get("flags", 0) & 1 for n in nodes), 0, 0)
    struct.pack_into("<II", hdr, 0x20, bb_at, pool_at)
    struct.pack_into("<IIIIIII", hdr, 0x28, enum_at, imm_at, multi_at, io_at, multi_at, imm_at, imm_at)
    struct.pack_into("<IIIII", hdr, 0x44, 0, repl_at, multi_at, multi_at, 0)
    struct.pack_into("<IIIIIII", hdr, 0x58, 0, module_at, cat_off, 0, action_at, x6c_at, hash_at)
    out = bytearray(hdr)
    for k, r in enumerate(roots):
        out += struct.pack("<I16sHH", S("Command%d" % k), bytes([0x30 + k]) * 16, r, 0)
    for i, n in enumerate(nodes):
        name = n.get("name", "")
        out += struct.pack("<HHHBBIIII", n["type"], i, 0, n.get("flags", 0), 0, S(name), murmur3(name) if name else 0, 0,
                           bodies[i][0]) + bytes(0x14) + bytes([0x60 + i % 64]) * 16
    out += bb
    for _, b in bodies:
        out += b
    t = imm_at + 24
    for a in imm:
        out += struct.pack("<I", t)
        t += len(a)
    out += b"".join(imm)
    t = io_at + 48
    for a in io:
        out += struct.pack("<I", t)
        t += len(a)
    out += b"".join(io)
    out += tail
    check(len(out) == pool_at, "the built tree's layout")
    return bytes(out + S.b)


def read_tree(b):
    """the test's own reader of a tree: {name, cat, roots, nodes: [{type, name, hash, flags, imm, ins, outs, links}]}"""
    u = lambda o: struct.unpack_from("<I", b, o)[0]
    h = lambda o: struct.unpack_from("<H", b, o)[0]
    pool = u(0x24)
    st = lambda o: b[pool + o:b.index(0, pool + o)].decode()
    ncmd, nn = u(0x0C), u(0x10)
    imm_t, io_t = [u(u(0x2C) + 4 * t) for t in range(6)], [u(u(0x34) + 4 * j) for j in range(12)]
    out = {"name": st(u(8)), "cat": st(u(0x60)), "roots": [h(0x74 + 0x18 * c + 0x14) for c in range(ncmd)], "nodes": [],
           "queries": u(0x14)}
    starts = sorted(u(0x74 + 0x18 * ncmd + 0x3C * i + 0x14) for i in range(nn)) + [u(0x40)]
    for i in range(nn):
        e = 0x74 + 0x18 * ncmd + 0x3C * i
        body = u(e + 0x14)
        n = {"type": h(e), "index": h(e + 2), "flags": b[e + 6], "name": st(u(e + 8)), "hash": u(e + 0xC), "imm": [], "ins": [],
             "outs": [], "links": {}, "guid": b[e + 0x2C:e + 0x3C]}
        for t in range(6):
            f, c = struct.unpack_from("<II", b, body + 8 * t)
            for k in range(f, f + c):
                a = imm_t[t] + IMM_SIZE[t] * k
                raw = b[a + 8:a + IMM_SIZE[t]]
                n["imm"].append((TYPES[t], st(u(a)), u(a + 4), st(u(a + 8)) if t == 3 else raw))
            f, c = struct.unpack_from("<II", b, body + 0x30 + 16 * t)
            for k in range(f, f + c):
                a = io_t[2 * t] + IN_SIZE[t] * k
                src = struct.unpack_from("<h", b, a + 4)[0]
                n["ins"].append((TYPES[t], st(u(a)), src, u(a + 8), st(u(a + 12)) if t == 3 else b[a + 12:a + IN_SIZE[t]]))
            f, c = struct.unpack_from("<II", b, body + 0x30 + 16 * t + 8)
            for k in range(f, f + c):
                a = io_t[2 * t + 1] + OUT_SIZE[t] * k
                n["outs"].append((TYPES[t], st(u(a) & 0x7FFFFFFF)) + ((st(u(a + 4)),) if t == 5 else ()))
        tot = sum(b[body + 0x90 + 2 * t] for t in range(10))
        offs = [u(body + 0xA4 + 4 * k) for k in range(tot)]
        k = 0
        for lt in range(10):
            for _ in range(b[body + 0x90 + 2 * lt]):
                end = offs[k + 1] if k + 1 < tot else min(x for x in starts if x > body)
                n["links"].setdefault(lt, []).append((u(offs[k]), st(u(offs[k] + 4)) if lt != 3 else None, b[offs[k] + 8:end]))
                k += 1
        out["nodes"].append(n)
    return out


def corpus():
    """(the made-up game) a tree whose nodes are the uses of each class the schema is made of: a sequence, the selectors,
    a simultaneous; a OneShot class (an enum, a float, a string and a vec3 input, a pointer output), an Execute of Generic
    (its float's values 1.0, 1.0 and 2.0); and the refused: a query, an event node, a pointer input, two shapes of one
    class, a module call. An input with no default (its NodeDefinition's an enum's name, its one use connected)"""
    return build_tree("TestCorpus.action.root", [
        {"type": 2, "links": {2: [("C", 1, ""), ("C", 2, ""), ("C", 3, ""), ("C", 4, ""), ("C", 5, "")]}},
        {"type": 7, "imm": [("int", "Timing", 0, 0)], "ins": [("bool", "Input", -1, False, 0x01800000)],
         "links": {2: [("C", 6, "True"), ("C", 7, "False")]}},
        {"type": 1, "imm": [("int", "Value", 0, 0)], "ins": [("int", "Input", -1, 2, 0x01800000)],
         "links": {2: [("S32", 6, 2), ("S32", 7, 0)]}},
        {"type": 6, "imm": [("int", "History", 0, 0)], "links": {2: [("F", 6, 1.0), ("F", 7, 3.0)]}},
        {"type": 3, "imm": [("int", "EndPolicy", 0, 0)], "links": {2: [("C", 10, ""), ("C", 11, "")]}},
        {"type": 0, "name": "QueryTestThing", "flags": 1, "imm": [("int", "Count", 0, 0)]},
        {"type": 0, "name": "OneShotTestDo", "imm": [("bool", "EveryFrame", False, 0)],
         "ins": [("int", "Mode", -1, 3, 0x01800000), ("float", "Speed", -1, 9.0, 0x00800000),
                 ("string", "Label", -1, "x", 0x00800000), ("vec3", "Offset", -1, (0, 1, 0), 0x01800000)],
         "outs": [("int", "Done"), ("ptr", "Handle", "game::Thing")]},
        {"type": 0, "name": "ExecuteTestWait", "imm": [("float", "Time", 1.0, 0)]},
        {"type": 0, "name": "ExecuteTestEvent", "imm": [("bool", "Once", False, 0)]},
        {"type": 0, "name": "OneShotTestPtr", "ins": [("ptr", "Target", -1, "game::Actor", 0x01800000)]},
        {"type": 0, "name": "ExecuteTestWait", "imm": [("float", "Time", 1.0, 0)]},
        {"type": 0, "name": "ExecuteTestWait", "imm": [("float", "Time", 2.0, 0)]},
        {"type": 0, "name": "OneShotTestTwo", "imm": [("int", "A", 0, 0)]},
        {"type": 0, "name": "OneShotTestTwo", "imm": [("int", "B", 0, 0)]},
        {"type": 0, "name": "OneShotTestNeed", "ins": [("int", "Kind", 5, 0, 0)]},
        {"type": 0, "name": "TestThing.module", "flags": 2},
    ], [0])


DEFS = {
    "OneShotTestDo": {"Inputs": {"Float": {"Speed": {"default": "1.5"}}, "String": {"Label": {"default": ""}},
                                 "test::Mode": {"Mode": {"default": "Fast"}}, "Vector3": {"Offset": {"default": None}}},
                      "Tags": ["OneShot"]},
    "ExecuteTestWait": {"Inputs": {}, "Tags": ["Execute", "Generic"]},
    "QueryTestThing": {"Inputs": {}, "Tags": ["Query", "Generic"]},
    "ExecuteTestEvent": {"Inputs": {}, "Tags": ["Execute", "Generic", "EventNode"]},
    "OneShotTestPtr": {"Inputs": {"const game::Actor": {"Target": {"default": "nullptr"}}}, "Tags": ["OneShot"]},
    "OneShotTestTwo": {"Inputs": {}, "Tags": ["OneShot"]},
    "OneShotTestNeed": {"Inputs": {"test::Kind": {"Kind": {"default": "Big"}}}, "Tags": ["OneShot"]},
}


class Harness:
    def __init__(self, cc, tmp):
        self.tmp = tmp
        (tmp / "ainb_harness.c").write_text(HARNESS, encoding="utf-8")
        self.exe = tmp / ("ainb_harness.exe" if WINDOWS else "ainb_harness")
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-I", str(ROOT / "host"),
                        str(tmp / "ainb_harness.c"), str(ROOT / "host/mod_ainb.c"), str(ROOT / "host/mod_ainb_model.c"), str(ROOT / "host/mod_ainb_add.c"), str(ROOT / "host/byml.c"), str(ROOT / "host/mod_json.c"),
                        str(ROOT / "host/restbl.c"), "-o", str(self.exe), "-lm"], check=True)
        self.n = 0

    def run(self, *args):
        r = subprocess.run([str(self.exe), *map(str, args)], capture_output=True, text=True, encoding="utf-8", timeout=600)
        check(r.returncode == 0, "the harness failed (exit %d) on %s\n%s%s" % (r.returncode, args[0], r.stdout, r.stderr))
        return r.stdout

    def change(self, data, *ops):
        self.n += 1
        d = self.tmp / ("c%d" % self.n)
        d.mkdir()
        (d / "in.ainb").write_bytes(data)
        files = []
        for i, op in enumerate(ops):
            (d / ("op%d.json" % i)).write_text(json.dumps(op), encoding="utf-8")
            files.append(d / ("op%d.json" % i))
        said = self.run("change", d / "in.ainb", d / "out.ainb", *files)
        return said, (d / "out.ainb").read_bytes()


def differs_only(a, b, spans):
    """1 when b is a with only the bytes of spans [(at, len)] changed (b may be longer: strings appended)"""
    a2 = bytearray(b[:len(a)])
    for at, n in spans:
        a2[at:at + n] = a[at:at + n]
    return bytes(a2) == a


def made_up_checks(h):
    data, at = made_up()
    said, same = h.change(data)
    check(same == data, "a file read and written with no change is not the same bytes")
    d = h.tmp / "j"
    d.mkdir()
    (d / "t.ainb").write_bytes(data)
    check("nodes 3" in h.run("json", d / "t.ainb", d / "t.json"), "the reader's node count")
    j = json.loads((d / "t.json").read_text(encoding="utf-8"))
    check(j["name"] == "TestTree.action.root" and j["category"] == "AI" and j["commands"] == [{"name": "Root", "root": 0}],
          "the JSON's name, category and commands: %r" % {k: j[k] for k in ("name", "category", "commands")})
    n1 = j["nodes"][1]
    check([n["name"] for n in j["nodes"]] == ["", "QueryTestThing", "OneShotTestDo"] and j["nodes"][0]["type"] == 2,
          "the JSON's nodes: %r" % [(n["type"], n["name"]) for n in j["nodes"]])
    check(n1["params"] == [{"type": "int", "name": "Count", "flags": 0x80000000, "value": 0},
                           {"type": "float", "name": "Speed", "flags": 0, "value": 1.5},
                           {"type": "string", "name": "Label", "flags": 0, "value": "a"}], "the JSON's parameters: %r" % n1["params"])
    check(n1["inputs"] == [{"type": "int", "name": "Fed", "from": 2, "output": 0, "flags": 0, "value": 0},
                           {"type": "float", "name": "In", "from": -1, "output": 0, "flags": 0x00800000, "value": 2}],
          "the JSON's inputs: %r" % n1["inputs"])
    check(j["nodes"][2]["outputs"] == [{"type": "int", "name": "Value"}] and
          j["nodes"][2]["params"] == [{"type": "vec3", "name": "Offset", "flags": 0, "value": [1, 2, 3]}],
          "the JSON's outputs and a vec3: %r" % j["nodes"][2])
    check(j["nodes"][0]["links"] == [{"type": 2, "to": 1, "name": ""}, {"type": 2, "to": 2, "name": ""}], "the JSON's links")
    check(j["blackboard"] == [{"type": "int", "name": "Mode", "value": 3}, {"type": "float", "name": "Fear", "value": 0.5}],
          "the JSON's blackboard: %r" % j["blackboard"])
    # each change: its bytes only
    said, out = h.change(data, {"op": "param", "node": "QueryTestThing", "name": "Speed", "value": 4.25})
    e = at["imm"][(2, 0)]
    check("change 1 made" in said and differs_only(data, out, [(e + 8, 4)]) and struct.unpack_from("<f", out, e + 8)[0] == 4.25
          and len(out) == len(data), "a float parameter changed: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 2, "name": "Offset", "value": [4, 5, 6]})
    e = at["imm"][(4, 0)]
    check("made" in said and differs_only(data, out, [(e + 8, 12)]) and struct.unpack_from("<3f", out, e + 8) == (4, 5, 6),
          "a vec3 parameter changed: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 1, "name": "Label", "value": "flee now"})
    e = at["imm"][(3, 0)]
    off = struct.unpack_from("<I", out, e + 8)[0]
    check("made" in said and out[at["pool"] + off:].split(b"\0")[0] == b"flee now" and len(out) == len(data) + 9
          and differs_only(data, out, [(e + 8, 4)]), "a string parameter: its new string appended to the pool: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 1, "name": "Label", "value": "Speed"})
    check(len(out) == len(data) and struct.unpack_from("<I", out, at["imm"][(3, 0)] + 8)[0] ==
          data[at["pool"]:].index(b"\0Speed\0") + 1, "a string the pool has already is not appended again")
    said, out = h.change(data, {"op": "input", "node": 1, "name": "In", "value": 9.5})
    e = at["io"][(4, 0)]
    check("made" in said and differs_only(data, out, [(e + 12, 4)]) and struct.unpack_from("<f", out, e + 12)[0] == 9.5,
          "an input's own value changed: %s" % said)
    said, out = h.change(data, {"op": "blackboard", "name": "Fear", "value": 0.25})
    check("made" in said and differs_only(data, out, [(at["bb_values"] + 4, 4)]) and
          struct.unpack_from("<f", out, at["bb_values"] + 4)[0] == 0.25, "a blackboard default changed: %s" % said)
    said, out = h.change(data, {"op": "link", "node": 0, "link": 1, "to": 1})
    e = at["links"][(0, 1)]
    check("made" in said and differs_only(data, out, [(e, 4)]) and struct.unpack_from("<I", out, e)[0] == 1,
          "a child link led to another node: %s" % said)
    # refused, with why; the file unchanged
    for op, want in (
            ({"op": "param", "node": 1, "name": "Count", "value": 2}, "bound to the blackboard"),
            ({"op": "input", "node": 1, "name": "Fed", "value": 2}, "fed by another node"),
            ({"op": "param", "node": 1, "name": "Speed", "value": "fast"}, "is a float"),
            ({"op": "param", "node": 1, "name": "Speed", "value": True}, "is a float"),
            ({"op": "param", "node": 2, "name": "Offset", "value": [1, 2]}, "is a vec3"),
            ({"op": "blackboard", "name": "Mode", "value": 1.5}, "is an int"),
            ({"op": "param", "node": 7, "name": "Speed", "value": 1}, "no node 7"),
            ({"op": "param", "node": "NoSuchNode", "name": "Speed", "value": 1}, "no node NoSuchNode"),
            ({"op": "param", "node": 1, "name": "Nope", "value": 1}, "has no parameter Nope"),
            ({"op": "blackboard", "name": "Nope", "value": 1}, "no entry Nope"),
            ({"op": "link", "node": 0, "link": 2, "to": 1}, "has 2 children"),
            ({"op": "link", "node": 1, "link": 0, "to": 2}, "has 0 children"),
            ({"op": "link", "node": 0, "link": 0, "to": 0}, "lead to itself"),
            ({"op": "grow", "node": 0}, "param, input, blackboard, link or root")):
        said, out = h.change(data, op)
        check("refused" in said and want in said and out == data, "%r: not refused as %r: %s" % (op, want, said))
    print("ok: a made-up AINB read, shown as JSON, and changed in place (a parameter, an input, a blackboard default, a "
          "link, a new string); refusals")
    # a content stage's tree from a pack: renamed, changed
    pack = arch.sarc({"AI/TestTree.action.root.ainb": data, "Actor/Obj_X.engine__actor__ActorParam.bgyml": b"YB"})
    d = h.tmp / "tree"
    d.mkdir()
    (d / "p.sarc").write_bytes(pack)
    spec = {"tree": 1, "name": "M00000001_Flee.action.root", "from": "AI/TestTree.action.root.ainb",
            "patch": [{"op": "param", "node": 1, "name": "Speed", "value": 8}]}
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    said = h.run("tree", d / "p.sarc", d / "spec.json", d / "out.ainb")
    out = (d / "out.ainb").read_bytes()
    name_at = struct.unpack_from("<I", out, 8)[0]
    check(said.startswith("made") and out[at["pool"] + name_at:].split(b"\0")[0] == b"M00000001_Flee.action.root"
          and struct.unpack_from("<f", out, at["imm"][(2, 0)] + 8)[0] == 8, "a tree made from a pack's member: %s" % said)
    spec["from"] = "AI/Other.action.root.ainb"
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    check("has no AI/Other" in h.run("tree", d / "p.sarc", d / "spec.json", d / "x.ainb"), "a tree from a member the pack lacks")
    spec["from"], spec["patch"] = "AI/TestTree.action.root.ainb", [{"op": "link", "node": 0, "link": 5, "to": 1}]
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    said = h.run("tree", d / "p.sarc", d / "spec.json", d / "x.ainb")
    check(said.startswith("failed patch[0]:") and "children" in said, "a tree's refused change: %s" % said)
    print("ok: a content stage's tree: copied from the pack, renamed and changed")


SCHEMA_WANT = """longshot ainb schema 1
key test
class AI #1 1 0 -
param int Value 0
input int Input 2
class AI #2 3 0 -
class AI #3 1 0 -
param int EndPolicy 0
class AI #6 1 0 -
param int History 0
class AI #7 1 0 -
param int Timing 0
input bool Input false
deny AI ExecuteFullWait 2 - its category's NodeDefinition has no such class
deny AI ExecuteTestEvent 1 Execute,Generic,EventNode tagged EventNode
class AI ExecuteTestWait 3 0 Execute,Generic
param float Time 0x3f800000
deny AI OneShotFullDo 2 - its category's NodeDefinition has no such class
class AI OneShotTestDo 1 0 OneShot
param bool EveryFrame false
input int Mode 3
input float Speed 0x3fc00000
input string Label ""
input vec3 Offset 0x00000000,0x3f800000,0x00000000
output int Done -
output ptr Handle game::Thing
class AI OneShotTestNeed 1 0 OneShot
input int Kind -
deny AI OneShotTestPtr 1 OneShot an input of it is a pointer (it needs a node or the blackboard to give it)
deny AI OneShotTestTwo 2 OneShot its parameters differ between the game's trees
deny AI QueryFullThing 2 - its category's NodeDefinition has no such class
deny AI QueryTestThing 1 Query,Generic tagged Query (a condition: it needs data links)
deny AI TestThing.module 1 - its category's NodeDefinition has no such class
tree AI/TestCorpus.ainb AI 0
tree AI/TestFull.ainb AI 1
"""

ADD = [   # (the made-up tree's node 0 is a sequence of nodes 1 and 2; command 0 starts at it)
    {"id": "Wrap", "kind": "sequence", "children": ["Do", {"command": 0}]},
    {"id": "Do", "class": "OneShotTestDo", "params": {"EveryFrame": True}, "inputs": {"Speed": 3.5, "Label": "hi"}},
    {"id": "Pick", "kind": "selector.bool", "inputs": {"Input": True}, "children": {"true": "Wait", "false": 2}},
    {"id": "Wait", "class": "ExecuteTestWait", "params": {"Time": 0.25}},
    {"id": "Cases", "kind": "selector.int", "cases": [{"is": 4, "child": "Wait"}], "default": 1},
    {"id": "Dice", "kind": "selector.random", "children": ["Cases", 1], "weights": [2, 0.5]},
]
PATCH = [{"op": "root", "command": 0, "to": "Wrap"}, {"op": "link", "node": 0, "link": 1, "to": "Pick"},
         {"op": "param", "node": "Do", "name": "EveryFrame", "value": False}, {"op": "link", "node": "Pick", "link": 1, "to": "Dice"}]


NODE_SCHEMA = r'''
import fs from "node:fs";
import { TreeSchemaBuilder, parseSchema, checkTreeAdds, scanTreeSchema } from "%s";
const [mode, arg, key] = process.argv.slice(2);
if (mode === "build") {
  const b = new TreeSchemaBuilder();
  for (const line of fs.readFileSync(arg, "utf8").split("\n").filter(Boolean)) {
    const [kind, a, file] = line.split(" ");
    if (kind === "def") b.definitions(a, fs.readFileSync(file));
    else b.tree(a === "-" ? null : a, fs.readFileSync(file));
  }
  process.stdout.write(b.end(key));
} else if (mode === "romfs") {
  process.stdout.write(scanTreeSchema(arg).text);
} else {
  const schema = parseSchema(fs.readFileSync(arg, "utf8"));
  for (const decl of JSON.parse(fs.readFileSync(key, "utf8"))) console.log(JSON.stringify(checkTreeAdds(schema, decl)));
}
'''


def node_run(tmp, *args, timeout=120):
    """lib/ainb.js run by node with args, its output; None without node"""
    import shutil
    if not shutil.which("node"):
        print("SKIP: no node: the fake game's schema is not compared")
        return None
    script = tmp / "schema.mjs"
    script.write_text(NODE_SCHEMA % (ROOT / "assets/modding/packages/mod-tools/lib/ainb.js").as_uri(), encoding="utf-8")
    r = subprocess.run(["node", str(script), *map(str, args)], capture_output=True, text=True, encoding="utf-8", timeout=timeout)
    check(r.returncode == 0, "lib/ainb.js failed: %s" % r.stderr[-2000:])
    return r.stdout


def node_schema(tmp, items, key):
    (tmp / "node-list.txt").write_text("".join("%s %s %s\n" % it for it in items), encoding="utf-8")
    return node_run(tmp, "build", tmp / "node-list.txt", key)


def add_checks(h):
    """the schema made of a made-up game (its NodeDefinition and its trees), and a made-up tree given new nodes by it:
    each byte of the new nodes read back by the format's rules, the tree's own nodes as they were; and what is refused"""
    import test_mod_patch as tp
    d = h.tmp / "add"
    d.mkdir()
    defs = {k: {"Inputs": v["Inputs"], "Tags": v["Tags"]} for k, v in DEFS.items()}
    (d / "def.byml").write_bytes(tp.byml(defs))
    (d / "corpus.ainb").write_bytes(corpus())
    full, _ = made_up_full()
    (d / "full.ainb").write_bytes(full)
    (d / "list.txt").write_text("def AI %s\ntree AI/TestCorpus.ainb %s\ntree AI/TestFull.ainb %s\ntree - %s\n" % (
        d / "def.byml", d / "corpus.ainb", d / "full.ainb", d / "full.ainb"), encoding="utf-8")
    said = h.run("schema", d / "schema.txt", d / "list.txt")
    got = (d / "schema.txt").read_text(encoding="utf-8")
    check(said.startswith("def AI 1") and "schema 3 0" in said, "the made-up schema: %s" % said)
    if got != SCHEMA_WANT:
        import difflib
        raise SystemExit("test_mod_ainb: FAIL: the schema made of the made-up game:\n" +
                         "".join(difflib.unified_diff(SCHEMA_WANT.splitlines(True), got.splitlines(True))))
    print("ok: the schema of a made-up game: the built-ins, a OneShot and an Execute class with their defaults (the "
          "NodeDefinition's, else the trees' own values), and the classes refused, each with why")
    js = node_schema(h.tmp, [("def", "AI", d / "def.byml"), ("tree", "AI/TestCorpus.ainb", d / "corpus.ainb"),
                             ("tree", "AI/TestFull.ainb", d / "full.ainb"), ("tree", "-", d / "full.ainb")], "test")
    if js is not None:
        check(js == got, "the fake game's schema (lib/ainb.js) is not the host's:\n%s" % js)
        print("ok: the fake game's schema builder (assets/modding/packages/mod-tools/lib/ainb.js) makes the same bytes")
    data, _ = made_up()
    pack = arch.sarc({"AI/TestTree.action.root.ainb": data, "AI/TestFull.action.root.ainb": full})
    (d / "p.sarc").write_bytes(pack)
    runs = [0]

    def tree(add, patch, schema=True, frm="AI/TestTree.action.root.ainb"):
        runs[0] += 1
        spec = {"tree": 1, "name": "M00000001_Brave.action.root", "from": frm, "add": add, "patch": patch}
        (d / ("s%d.json" % runs[0])).write_text(json.dumps(spec), encoding="utf-8")
        args = [d / "p.sarc", d / ("s%d.json" % runs[0]), d / ("o%d.ainb" % runs[0])] + ([d / "schema.txt"] if schema else [])
        said = h.run("tree", *args)
        return said, (d / ("o%d.ainb" % runs[0])).read_bytes() if said.startswith("made") else None

    said, out = tree(ADD, PATCH)
    check(out is not None, "a tree given new nodes: %s" % said)
    fake = []
    old, new = read_tree(data), read_tree(out)
    n0 = len(old["nodes"])
    W, D, P, T, C, R = range(n0, n0 + 6)
    check(new["name"] == "M00000001_Brave.action.root" and len(new["nodes"]) == n0 + 6 and new["roots"] == [W] and
          new["queries"] == old["queries"], "the new tree's name, nodes, root and queries: %r" % {k: new[k] for k in ("name", "roots", "queries")})
    for i in range(n0):   # (the tree's own nodes: as they were, node 0's second child aside)
        a, b = old["nodes"][i], new["nodes"][i]
        if i == 0:
            check(b["links"][2][0][0] == 1 and b["links"][2][1][0] == P, "node 0's links: %r" % b["links"])
            b = dict(b, links=a["links"])
        check(a == b, "node %d of the tree changed:\n%r\n%r" % (i, a, b))
    nw = new["nodes"]
    check([(n["type"], n["name"], n["flags"], n["index"]) for n in nw[n0:]] ==
          [(2, "", 0, W), (0, "OneShotTestDo", 0, D), (7, "", 0, P), (0, "ExecuteTestWait", 0, T), (1, "", 0, C), (6, "", 0, R)],
          "the new nodes' types, names, flags: %r" % [(n["type"], n["name"], n["flags"]) for n in nw[n0:]])
    check(nw[D]["hash"] == murmur3("OneShotTestDo") and nw[W]["hash"] == 0, "a new node's name hash")
    check(len({n["guid"] for n in nw}) == len(nw), "every node's GUID its own")
    f = lambda v: struct.pack("<f", v)
    check(nw[W]["imm"] == [] and [x[:2] for x in nw[W]["links"][2]] == [(D, ""), (0, "")], "the wrapping sequence: %r" % nw[W])
    check(nw[D]["imm"] == [("bool", "EveryFrame", 0, struct.pack("<I", 0))], "the OneShot's parameter (its patch): %r" % nw[D]["imm"])
    check(nw[D]["ins"] == [("int", "Mode", -1, 0x01800000, struct.pack("<i", 3)), ("float", "Speed", -1, 0x00800000, f(3.5)),
                           ("string", "Label", -1, 0x00800000, "hi"), ("vec3", "Offset", -1, 0x01800000, f(0) + f(1) + f(0))],
          "the OneShot's inputs (given, and their defaults): %r" % nw[D]["ins"])
    check(nw[D]["outs"] == [("int", "Done"), ("ptr", "Handle", "game::Thing")] and not nw[D]["links"], "the OneShot's outputs: %r" % nw[D]["outs"])
    check(nw[P]["imm"] == [("int", "Timing", 0, struct.pack("<i", 0))] and nw[P]["ins"] == [("bool", "Input", -1, 0x00800000, struct.pack("<I", 1))]
          and [x[:2] for x in nw[P]["links"][2]] == [(T, "True"), (R, "False")], "the bool selector (its false patched to Dice): %r" % nw[P])
    check(nw[T]["imm"] == [("float", "Time", 0, f(0.25))], "the Execute's parameter: %r" % nw[T]["imm"])
    check([(x[0], x[2]) for x in nw[C]["links"][2]] == [(T, struct.pack("<Ii", 0, 4)), (1, struct.pack("<Ii", 0, 0))],
          "the int selector's cases and default: %r" % nw[C]["links"])
    check([(x[0], x[2]) for x in nw[R]["links"][2]] == [(C, struct.pack("<I", 0) + f(2)), (1, struct.pack("<I", 0) + f(0.5))],
          "the random selector's weights: %r" % nw[R]["links"])
    (d / "made.ainb").write_bytes(out)
    check(h.run("model", d / "made.ainb", d / "again.ainb").startswith("written") and (d / "again.ainb").read_bytes() == out,
          "the tree made, read again by the model: not the same")
    (d / "src.ainb").write_bytes(data)
    check(h.run("check", d / "src.ainb", d / "made.ainb", 6).startswith("refused node 0 changed"),
          "the check: node 0 (its patched link) not seen as changed")
    check(h.run("check", d / "src.ainb", d / "made.ainb", 6, "0").startswith("checked"), "the check of the tree made")
    check(h.run("check", d / "src.ainb", d / "made.ainb", 5, "0").startswith("refused the tree made has 9 nodes, not 8"),
          "the check: a count of new nodes not the file's")
    bad = bytearray(out)   # (the check: an old node's parameter changed behind the mod's back)
    e = new["nodes"][1]
    at = struct.unpack_from("<I", out, struct.unpack_from("<I", out, 0x2C)[0] + 8)[0]
    struct.pack_into("<f", bad, at + 8, 99.0)
    (d / "bad.ainb").write_bytes(bytes(bad))
    said = h.run("check", d / "src.ainb", d / "bad.ainb", 6, "0")
    check(said.startswith("refused node 1 changed, which nothing named"), "the check misses a changed node: %s" % said)
    print("ok: a made-up tree given six new nodes (a sequence wrapping a command's root, a OneShot, the three selectors, "
          "an Execute) and changes naming them: every new byte read back, every old node the same")
    for add, patch, want, kw in (
            ([{"id": "X", "class": "OneShotTestDoo"}], [{"op": "root", "command": 0, "to": "X"}], "add[0] (X): OneShotTestDoo is no class the game's AI trees use", {}),
            ([{"id": "X", "class": "OneShotTestDoo"}], [], "near it: OneShotTestDo", {}),
            ([{"id": "X", "class": "QueryTestThing"}], [], "QueryTestThing may not be a new node: tagged Query", {}),
            ([{"id": "X", "class": "OneShotTestPtr"}], [], "an input of it is a pointer", {}),
            ([{"id": "X", "class": "ExecuteTestEvent"}], [], "tagged EventNode", {}),
            ([{"id": "X", "class": "OneShotTestDo", "params": {"Speeed": 1}}], [], 'has no parameter "Speeed" (its parameters: bool EveryFrame)', {}),
            ([{"id": "X", "class": "OneShotTestDo", "params": {"Speed": 1}}], [], 'it is an input, in "inputs"', {}),
            ([{"id": "X", "class": "OneShotTestDo", "inputs": {"Speed": "fast"}}], [], "input Speed is a float", {}),
            ([{"id": "X", "class": "OneShotTestDo", "inputs": {"Offset": [1, 2]}}], [], "is a vec3", {}),
            ([{"id": "X", "class": "OneShotTestNeed"}], [], "input Kind has no default: give it a value", {}),
            ([{"id": "X", "class": "ExecuteTestWait"}], [], "add[0]: no command reaches it", {}),
            ([{"id": "X", "kind": "sequence", "children": [0]}], [{"op": "link", "node": 0, "link": 0, "to": "X"}], "leads back to itself", {}),
            ([{"id": "X", "kind": "selector.bool", "children": {"true": 1}}], [], "{ true: <node>, false: <node> }", {}),
            ([{"id": "X", "kind": "sequence", "children": [9]}], [], "children[0]: the tree has no node 9", {}),
            ([{"id": "X", "kind": "sequence", "children": ["Nope"]}], [], "no new node has the id Nope", {}),
            ([{"id": "X", "kind": "sequence", "children": [{"command": 3}]}], [], "names one of the tree's 1 commands", {}),
            ([{"id": "X", "kind": "loop", "children": [1]}], [], '"kind" is sequence, simultaneous', {}),
            ([{"id": "X", "kind": "sequence", "children": [1]}, {"id": "X", "kind": "sequence", "children": [1]}], [], "the id X is there twice", {}),
            ([{"id": "X", "kind": "selector.int", "cases": [{"is": 1, "child": 1}, {"is": 1, "child": 2}], "default": 1}], [], "case 1 is there twice", {}),
            ([{"id": "X", "kind": "sequence", "children": [1]}], [{"op": "root", "command": 0, "to": "X"}], "the tree has a child-replacement table", {"frm": "AI/TestFull.action.root.ainb"}),
            ([{"id": "X", "kind": "sequence", "children": [1]}], [{"op": "root", "command": 0, "to": "X"}], "tree schema (modcache/ainb-schema.txt) is not there", {"schema": False}),
            ([{"id": "X", "kind": "sequence", "children": [1]}], [{"op": "root", "command": 0, "to": "Y"}], "patch[0]: root's \"to\": the tree has no node Y", {})):
        said, out = tree(add, patch, **kw)
        check(out is None and want in said, "%r: not refused as %r: %s" % (add, want, said))
        if kw or not want.startswith(("add[0] (X): OneShotTestDoo", "near it", "QueryTestThing may", "an input of it",
                                      "tagged EventNode", "has no parameter", "it is an input", "input Speed", "is a vec3",
                                      "input Kind", "add[0]: no command")):
            continue
        fake.append(({"id": "Brave", "name": "M00000001_Brave.action.root", "def": {"from": "AI/TestCorpus.ainb", "add": add,
                                                                                  "patch": patch}}, want))
    (d / "fake.json").write_text(json.dumps([f[0] for f in fake] + [{"id": "Ok", "name": "x", "def": {
        "from": "AI/TestCorpus.ainb", "add": ADD, "patch": PATCH}}]), encoding="utf-8")
    js = node_run(h.tmp, "check", d / "schema.txt", d / "fake.json")
    if js is not None:
        lines = js.strip().splitlines()
        for (decl, want), line in zip(fake, lines):
            got = json.loads(line)
            check(any(want in p for p in got), "the fake game's check of %r: %r, not %r" % (decl["def"]["add"], got, want))
        check(json.loads(lines[-1]) == [], "the fake game refuses the tree the host takes: %s" % lines[-1])
        print("ok: the fake game's check of new nodes (lib/ainb.js) refuses them as the host does, in its words")
    print("ok: new nodes refused, each with why and the alternatives: an unknown class (the near ones named), a class of "
          "the refused kinds, a parameter or input not its class's or of another type, an input with no default, a node "
          "no command reaches, a cycle, children not of the kind's shape or not nodes, ids twice, a tree with a "
          "child-replacement table, no schema")


def files_check(h, folder):
    """every .ainb under folder (this PC's own copies): read, shown, and changed to the values the file has (its first
    constant float, int or bool parameter, its first child link, its first int or float blackboard entry), which must give
    the same bytes. Prints the counts; keeps nothing"""
    lines = []
    for p in sorted(Path(folder).rglob("*")):
        if not p.is_file() or p.read_bytes()[:4] != b"AIB ":
            continue
        j = h.tmp / "one.json"
        out = h.run("json", p, j)
        ops = []
        if out.startswith("nodes"):
            m = json.loads(j.read_text(encoding="utf-8"))
            for n in m["nodes"]:
                ps = [x for x in n["params"] if x["type"] in ("int", "float", "bool") and not x["flags"] & 0x80000000
                      and x["value"] is not None
                      and sum(1 for y in n["params"] if y["name"] == x["name"]) == 1]
                named = sum(1 for y in m["nodes"] if y["name"] == n["name"])
                if ps and n["name"] and named == 1:
                    ops.append({"op": "param", "node": n["name"], "name": ps[0]["name"], "value": ps[0]["value"]})
                    break
            for n in m["nodes"]:
                kids = [x for x in n["links"] if x["type"] == 2]
                if kids and kids[0]["to"] != n["index"]:
                    ops.append({"op": "link", "node": n["index"], "link": 0, "to": kids[0]["to"]})
                    break
            for e in m["blackboard"]:
                if e["type"] in ("int", "float") and e.get("value") is not None and sum(1 for y in m["blackboard"] if y["name"] == e["name"]) == 1:
                    ops.append({"op": "blackboard", "name": e["name"], "value": e["value"]})
                    break
        # (a float shown with 9 digits is the same float again)
        lines.append(str(p) + "\t" + "\x01".join(json.dumps(o) for o in ops))
    (h.tmp / "list.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    said = h.run("files", h.tmp / "list.txt")
    print(said.strip())
    last = said.strip().splitlines()[-1].split()
    check(last[0] == "files" and last[1] == last[3] and last[5] == "0", "not every file read back the same: %s" % said)
    print("ok: %s files read, shown and changed to their own values: the same bytes" % last[1])


def ainb_files(folder):
    """the AINB files under folder"""
    return [p for p in sorted(Path(folder).rglob("*")) if p.is_file() and p.read_bytes()[:4] == b"AIB "]


def models_check(h, folder):
    """every .ainb under folder (this PC's own copies) read whole into the model and written back: the same bytes. Prints
    the counts; keeps nothing"""
    files = ainb_files(folder)
    check(files, "no AINB file under %s" % folder)
    (h.tmp / "list.txt").write_text("".join(str(p) + "\n" for p in files), encoding="utf-8")
    said = h.run("models", h.tmp / "list.txt")
    print(said.strip())
    last = said.strip().splitlines()[-1].split()
    check(last[0] == "files" and last[1] == last[3] and last[5] == "0", "not every file came back the same: %s" % said)
    print("ok: %s files through the model writer: the same bytes" % last[1])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--files", help="(this PC only) a folder of the game's own .ainb files")
    p.add_argument("--romfs", help="(this PC only) the game's RomFS: every AINB in it, loose and in the packs, through the "
                   "model writer (skips when the folder has no Pack/ZsDic.pack.zs)")
    p.add_argument("--model", action="store_true", help="with --files: each file through the model writer, the same bytes")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-ainb-") as tmp:
        h = Harness(a.cc, Path(tmp))
        if a.romfs is not None:
            romfs_check(a.cc, Path(tmp), a.romfs)
            return
        if a.files:
            if a.model:
                models_check(h, a.files)
            else:
                files_check(h, a.files)
            return
        made_up_checks(h)
        model_checks(h)
        add_checks(h)
    print("PASS: AINB read, shown and changed in place (host/mod_ainb.c)")


if __name__ == "__main__":
    main()
