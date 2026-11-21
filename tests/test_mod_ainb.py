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
    if (argc == 5 && !strcmp(argv[1], "tree")) {   /* tree <pack> <spec> <out> */
        size_t pn = 0, sn = 0, on = 0;
        char *pack = load(argv[2], &pn), *spec = load(argv[3], &sn);
        unsigned char *out = NULL;
        if (!mod_ainb_tree((const unsigned char *)pack, pn, spec, sn, &out, &on, why, sizeof why)) return printf("failed %s\n", why), 0;
        save(argv[4], out, on);
        printf("made %zu\n", on);
        free(out), free(pack), free(spec);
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
typedef struct { int files, same, bad; } Counts;
static Counts counts;
/* each AINB through the model: the same bytes */
static void one(const char *where, const char *name, const uint8_t *data, size_t n) {
    char why[300];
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
    if (argc != 3) return 2;   /* <ZsDic.pack.zs> <list of the RomFS's .ainb and .pack.zs files> */
    size_t n = 0, dn = 0, ln = 0;
    unsigned char *z = load(argv[1], &n), *dp = z ? unzstd(z, n, &dn) : NULL;
    if (!dp || !restbl_sarc_each(dp, dn, add_dict, NULL)) return printf("no dictionaries in %s\n", argv[1]), 0;
    char *list = (char *)load(argv[2], &ln), *line = list;
    list[ln] = 0;
    int packs = 0, unread = 0;
    while (line && *line) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        size_t fn = 0;
        unsigned char *f = load(line, &fn);
        const size_t l = strlen(line);
        if (f && l > 5 && !strcmp(line + l - 5, ".ainb")) one(line, "", f, fn);
        else if (f) {
            size_t pn = 0;
            unsigned char *p = unzstd(f, fn, &pn);
            pack_path = line;
            if (p && restbl_sarc_each(p, pn, member, NULL)) packs++;
            else unread++;
            free(p);
        }
        free(f);
        line = end ? end + 1 : NULL;
    }
    printf("packs %d unread %d\n", packs, unread);
    printf("files %d same %d bad %d\n", counts.files, counts.same, counts.bad);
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
    files = [p for p in sorted(root.rglob("*")) if p.is_file() and (p.name.endswith(".ainb") or p.name.endswith(".pack.zs"))
             and p != zsdic]
    (tmp / "romfs.txt").write_text("".join(str(p) + "\n" for p in files), encoding="utf-8")
    (tmp / "romfs_harness.c").write_text(ROMFS_HARNESS, encoding="utf-8")
    exe = tmp / ("romfs_harness.exe" if WINDOWS else "romfs_harness")
    subprocess.run([cc, "-std=gnu11", "-O2", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I",
                    str(ROOT / "host"), "-I", str(ZSTD), str(tmp / "romfs_harness.c"), str(ROOT / "host/mod_ainb.c"),
                    str(ROOT / "host/mod_ainb_model.c"), str(ROOT / "host/mod_json.c"), str(ROOT / "host/restbl.c"),
                    *(str(ZSTD / f) for f in ZSTD_SOURCES), "-o", str(exe), "-lm"], check=True)
    r = subprocess.run([str(exe), str(zsdic), str(tmp / "romfs.txt")], capture_output=True, text=True, timeout=1800)
    print(r.stdout.strip())
    last = r.stdout.strip().splitlines()[-1].split() if r.stdout.strip() else ["?"]
    check(r.returncode == 0 and last[0] == "files" and int(last[1]) > 0 and last[1] == last[3] and last[5] == "0",
          "not every AINB of the RomFS came back the same through the model: %s%s" % (r.stdout, r.stderr))
    print("ok: %s AINB files of the RomFS (every copy) through the model writer: the same bytes" % last[1])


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
    nm = [S(""), S("QueryTestThing"), S("OneShotTestDo"), S("ExecuteTestWait")]
    hashes = [0] + [murmur3(x) for x in ("QueryTestThing", "OneShotTestDo", "ExecuteTestWait")]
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


class Harness:
    def __init__(self, cc, tmp):
        self.tmp = tmp
        (tmp / "ainb_harness.c").write_text(HARNESS, encoding="utf-8")
        self.exe = tmp / ("ainb_harness.exe" if WINDOWS else "ainb_harness")
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-I", str(ROOT / "host"),
                        str(tmp / "ainb_harness.c"), str(ROOT / "host/mod_ainb.c"), str(ROOT / "host/mod_ainb_model.c"), str(ROOT / "host/mod_json.c"),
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
            ({"op": "grow", "node": 0}, "param, input, blackboard or link")):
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
    check(said.startswith("failed change 1:") and "children" in said, "a tree's refused change: %s" % said)
    print("ok: a content stage's tree: copied from the pack, renamed and changed")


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
    print("PASS: AINB read, shown and changed in place (host/mod_ainb.c)")


if __name__ == "__main__":
    main()
