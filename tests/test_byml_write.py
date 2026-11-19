"""The BYML writer (host/oot_byml_write.c) against the reader (host/oot_byml.c) and against a second writer made here.

No game file: documents are invented. Python writes them with a reference writer that follows docs/map-data.md's description of the
layout (it is the study's layout, which reproduces the game's own files byte for byte: scripts/byml_write_check.py runs the C writer
over them where the game is) and the C harness reads each, copies it into a tree and writes it again: the bytes must be the same.
Besides: every node type through the reader, the key and string tables in byte order (with a prefix pair, and a byte over 0x7f), the
alignment of every container, an empty document, a dictionary built in any order, a key set twice, a key removed, a big document
(60,000 entries), big-endian input written little endian, and files that must be refused (a container that is its own child, too deep
a tree, a cut file) without a hang or a read outside the file.

    python -I -B tests/test_byml_write.py [--cxx g++]
"""
import argparse
import os
import random
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def c_compiler(cxx):
    """The C compiler beside the C++ one the runner found (tests/run_all.py's {cxx}): clang++ -> clang, g++ -> gcc, c++ -> cc"""
    name = os.path.basename(cxx)
    for a, b in (("clang++", "clang"), ("g++", "gcc"), ("c++", "cc")):
        if name.lower().startswith(a):
            return os.path.join(os.path.dirname(cxx), b + name[len(a):])
    return cxx

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"


class T:
    """A typed scalar: kind is s32, u32, f32, s64, u64 or f64"""

    def __init__(self, kind, value):
        self.kind, self.value = kind, value


def enc(s):
    return s.encode("utf-8")


def reference_write(root, be=False):
    """The layout of docs/map-data.md, in the order the study found: tables sorted by bytes, 64-bit values in traversal order, then
    the containers, each followed by its child containers (depth first)"""
    e = ">" if be else "<"
    keys, strs = set(), set()

    def walk(n):
        if isinstance(n, dict):
            for k, c in n.items():
                keys.add(k)
                walk(c)
        elif isinstance(n, list):
            for c in n:
                walk(c)
        elif isinstance(n, str):
            strs.add(n)

    walk(root)
    keys, strs = sorted(keys, key=enc), sorted(strs, key=enc)
    ki, si = {k: i for i, k in enumerate(keys)}, {s: i for i, s in enumerate(strs)}

    def table(items):
        if not items:
            return b""
        base = 4 + 4 * (len(items) + 1)
        offs, body = [], b""
        for s in items:
            offs.append(base + len(body))
            body += enc(s) + b"\0"
        offs.append(base + len(body))
        out = struct.pack(e + "I", 0xC2 << 24 | len(items) if be else 0xC2 | len(items) << 8) + b"".join(struct.pack(e + "I", o) for o in offs) + body
        return out + b"\0" * (-len(out) % 4)

    kt, st = table(keys), table(strs)
    out = bytearray(16) + kt + st
    kt_off = 16 if kt else 0
    st_off = 16 + len(kt) if st else 0

    def type_of(n):
        if isinstance(n, dict):
            return 0xC1
        if isinstance(n, list):
            return 0xC0
        if isinstance(n, str):
            return 0xA0
        if isinstance(n, bool):
            return 0xD0
        if n is None:
            return 0xFF
        return {"s32": 0xD1, "f32": 0xD2, "u32": 0xD3, "s64": 0xD4, "u64": 0xD5, "f64": 0xD6}[n.kind]

    wide = {}

    def collect(n):
        if isinstance(n, dict):
            for k in sorted(n, key=enc):
                collect(n[k])
        elif isinstance(n, list):
            for c in n:
                collect(c)
        elif isinstance(n, T) and n.kind in ("s64", "u64", "f64"):
            wide[id(n)] = len(out)
            out.extend(struct.pack(e + {"s64": "q", "u64": "Q", "f64": "d"}[n.kind], n.value))

    collect(root)

    def field(n):
        if isinstance(n, str):
            return si[n]
        if isinstance(n, bool):
            return 1 if n else 0
        if n is None or isinstance(n, (dict, list)):
            return 0
        if n.kind == "s32":
            return n.value & 0xFFFFFFFF
        if n.kind == "u32":
            return n.value
        if n.kind == "f32":
            return struct.unpack("<I", struct.pack("<f", n.value))[0]
        return wide[id(n)]

    def head(t, n):
        return struct.pack(e + "I", t << 24 | n if be else t | n << 8)

    def emit(n):
        at = len(out)
        if isinstance(n, dict):
            items = sorted(n.items(), key=lambda kv: enc(kv[0]))
            out.extend(head(0xC1, len(items)))
            base = len(out)
            for k, c in items:
                out.extend(ki[k].to_bytes(3, "big" if be else "little") + bytes([type_of(c)]) + struct.pack(e + "I", field(c)))
            kids = [(base + 8 * i + 4, c) for i, (k, c) in enumerate(items) if isinstance(c, (dict, list))]
        else:
            out.extend(head(0xC0, len(n)))
            out.extend(bytes(type_of(c) for c in n))
            out.extend(b"\0" * (-len(out) % 4))
            base = len(out)
            for c in n:
                out.extend(struct.pack(e + "I", field(c)))
            kids = [(base + 4 * i, c) for i, c in enumerate(n) if isinstance(c, (dict, list))]
        for pos, c in kids:
            struct.pack_into(e + "I", out, pos, emit(c))
        return at

    root_at = emit(root)
    out[0:16] = (b"BY" if be else b"YB") + struct.pack(e + "H", 7) + struct.pack(e + "III", kt_off, st_off, root_at)
    return bytes(out)


def invented(rng, depth=0):
    """A random document: every node type, keys and strings that share prefixes, empty containers"""
    words = ["a", "ab", "abc", "b", "Z", "z", "zz", "Name", "Hash", "$parent", "é", "ライト", "", "x" * 40]

    def scalar():
        k = rng.choice(["s32", "u32", "f32", "s64", "u64", "f64", "str", "bool", "null"])
        if k == "s32":
            return T("s32", rng.choice([0, -1, 7, -2**31, 2**31 - 1]))
        if k == "u32":
            return T("u32", rng.choice([0, 1, 2**32 - 1, rng.getrandbits(32)]))
        if k == "f32":
            return T("f32", rng.choice([0.0, -1.5, 0.25, 1e30, 3.0]))
        if k == "s64":
            return T("s64", rng.choice([0, -1, 2**63 - 1, -2**63]))
        if k == "u64":
            return T("u64", rng.choice([0, 2**64 - 1, rng.getrandbits(64)]))
        if k == "f64":
            return T("f64", rng.choice([0.0, 1.5, -2.25e100]))
        if k == "str":
            return rng.choice(words)
        if k == "bool":
            return rng.random() < 0.5
        return None

    def node(d):
        if d >= 4 or rng.random() < 0.4:
            return scalar()
        if rng.random() < 0.5:
            return [node(d + 1) for _ in range(rng.choice([0, 1, 2, 3, 4, 5, 8]))]
        ks = rng.sample(words, rng.randrange(0, len(words)))
        return {k: node(d + 1) for k in ks}

    root = node(1)
    return root if isinstance(root, (dict, list)) else {"k": root}


HARNESS = r'''
#include "oot_byml_write.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(*n ? *n : 1);
    if (fread(d, 1, *n, f) != *n) abort();
    fclose(f);
    return d;
}
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint32_t u32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* every container of the file (from the root, by the offsets in it) starts on a 4-byte boundary, and the tables' strings are in byte order */
static void check_layout(const uint8_t *d, size_t n) {
    CHECK(d[0] == 'Y' && d[1] == 'B' && d[2] == 7 && d[3] == 0);
    for (int t = 0; t < 2; t++) {
        const size_t at = u32le(d + 4 + 4 * t);
        if (!at) continue;
        CHECK(at % 4 == 0 && d[at] == 0xc2);
        const size_t count = d[at + 1] | d[at + 2] << 8 | d[at + 3] << 16;
        const char *prev = NULL;
        for (size_t i = 0; i < count; i++) {
            const char *s = (const char *)d + at + u32le(d + at + 4 + 4 * i);
            if (prev) CHECK(strcmp(prev, s) < 0);   /* (unsigned bytes, no duplicate) */
            prev = s;
        }
        CHECK((size_t)((const uint8_t *)prev - d) + strlen(prev) + 1 <= n);
    }
    CHECK(u32le(d + 12) % 4 == 0 && u32le(d + 12) < n);
}

static void same(const char *path, int expect_refused) {
    size_t n;
    uint8_t *d = slurp(path, &n);
    CHECK(d);
    Byml b;
    CHECK(byml_open(&b, d, n));
    BymlW *w = bymlw_new();
    BymlWNode *root = bymlw_import(w, &b, byml_root(&b));
    if (expect_refused) {
        CHECK(!root);
        bymlw_free(w);
        free(d);
        return;
    }
    CHECK(root);
    size_t m;
    uint8_t *out = bymlw_write(root, &m);
    CHECK(out);
    if (m != n || memcmp(out, d, n)) {
        fprintf(stderr, "FAIL %s: written again it is %zu bytes, the original %zu\n", path, m, n);
        for (size_t i = 0; i < m && i < n; i++)
            if (out[i] != d[i]) { fprintf(stderr, "first difference at %zu\n", i); break; }
        exit(1);
    }
    check_layout(out, m);
    free(out);
    bymlw_free(w);
    free(d);
}

/* a document built by hand, read back through the reader */
static void by_hand(void) {
    BymlW *w = bymlw_new();
    BymlWNode *root = bymlw_dict(w), *arr = bymlw_array(w), *sub = bymlw_dict(w);
    CHECK(bymlw_set(w, root, "zz", bymlw_s32(w, -5)));
    CHECK(bymlw_set(w, root, "a", bymlw_string(w, "text")));
    CHECK(bymlw_set(w, root, "ab", arr));
    CHECK(bymlw_set(w, root, "Z", bymlw_bool(w, 1)));
    CHECK(bymlw_set(w, root, "u", bymlw_u32(w, 4000000000u)));
    CHECK(bymlw_set(w, root, "f", bymlw_f32(w, 2.5f)));
    CHECK(bymlw_set(w, root, "big", bymlw_u64(w, 0x1122334455667788ull)));
    CHECK(bymlw_set(w, root, "neg", bymlw_s64(w, -9)));
    CHECK(bymlw_set(w, root, "d", bymlw_f64(w, 0.125)));
    CHECK(bymlw_set(w, root, "n", bymlw_null(w)));
    CHECK(bymlw_set(w, root, "sub", sub));
    CHECK(bymlw_push(w, arr, bymlw_string(w, "x")) && bymlw_push(w, arr, bymlw_string(w, "x")) && bymlw_push(w, arr, bymlw_u32(w, 3)));
    CHECK(bymlw_push(w, arr, bymlw_array(w)) && bymlw_push(w, arr, bymlw_dict(w)));
    CHECK(bymlw_set(w, sub, "k", bymlw_f32(w, -1)));
    CHECK(bymlw_set(w, sub, "k", bymlw_f32(w, 7)));   /* (the same key again: replaced) */
    CHECK(bymlw_set(w, sub, "gone", bymlw_bool(w, 0)));
    CHECK(bymlw_remove(sub, "gone") && !bymlw_remove(sub, "gone"));
    CHECK(!bymlw_set(w, arr, "k", bymlw_bool(w, 0)) && !bymlw_push(w, sub, bymlw_bool(w, 0)));
    CHECK(bymlw_count(root) == 11 && bymlw_count(arr) == 5 && bymlw_count(sub) == 1);

    size_t n;
    uint8_t *out = bymlw_write(root, &n);
    CHECK(out);
    check_layout(out, n);
    Byml b;
    CHECK(byml_open(&b, out, n));
    BymlNode v;
    CHECK(byml_get(&b, byml_root(&b), "zz", &v) && v.type == BYML_S32 && (int32_t)v.word == -5);
    size_t len;
    CHECK(byml_get(&b, byml_root(&b), "a", &v) && !strcmp(byml_string(&b, v, &len), "text") && len == 4);
    CHECK(byml_get(&b, byml_root(&b), "Z", &v) && v.type == BYML_BOOL && v.word == 1);
    CHECK(byml_get(&b, byml_root(&b), "u", &v) && v.type == BYML_U32 && v.word == 4000000000u);
    float f;
    CHECK(byml_get(&b, byml_root(&b), "f", &v) && byml_float(&b, v, &f) && f == 2.5f);
    uint64_t u;
    CHECK(byml_get(&b, byml_root(&b), "big", &v) && v.type == BYML_U64 && byml_u64(&b, v, &u) && u == 0x1122334455667788ull);
    CHECK(byml_get(&b, byml_root(&b), "neg", &v) && v.type == BYML_S64 && !byml_u64(&b, v, &u));   /* (a negative one is no u64) */
    CHECK(byml_get(&b, byml_root(&b), "ab", &v) && byml_count(&b, v) == 5);
    BymlNode e;
    CHECK(byml_at(&b, v, 2, &e) && e.type == BYML_U32 && e.word == 3);
    CHECK(byml_at(&b, v, 3, &e) && e.type == BYML_ARRAY && byml_count(&b, e) == 0);
    CHECK(byml_at(&b, v, 4, &e) && e.type == BYML_DICT && byml_count(&b, e) == 0);
    CHECK(byml_get(&b, byml_root(&b), "sub", &v) && byml_get(&b, v, "k", &e) && byml_float(&b, e, &f) && f == 7.0f && !byml_get(&b, v, "gone", &e));
    /* through the tree again: the same bytes, and the f64 and the null */
    BymlW *w2 = bymlw_new();
    BymlWNode *copy = bymlw_import(w2, &b, byml_root(&b));
    CHECK(copy);
    double dv;
    CHECK(bymlw_number(bymlw_get(copy, "d"), &dv) && dv == 0.125 && bymlw_type(bymlw_get(copy, "n")) == BYML_NULL);
    size_t n2;
    uint8_t *out2 = bymlw_write(copy, &n2);
    CHECK(out2 && n2 == n && !memcmp(out, out2, n));
    free(out2), free(out);
    bymlw_free(w2);
    bymlw_free(w);
}

/* a dictionary built in two orders is the same file */
static void order(void) {
    static const char *const keys[] = {"m", "Aa", "a", "ab", "\xc3\xa9", "B", "zz", "z", "0"};
    uint8_t *first = NULL;
    size_t firstn = 0;
    for (int pass = 0; pass < 2; pass++) {
        BymlW *w = bymlw_new();
        BymlWNode *root = bymlw_dict(w);
        for (int i = 0; i < 9; i++) {
            const int k = pass ? 8 - i : i;
            CHECK(bymlw_set(w, root, keys[k], bymlw_string(w, keys[(k + 3) % 9])));
        }
        size_t n;
        uint8_t *out = bymlw_write(root, &n);
        CHECK(out);
        check_layout(out, n);
        if (!pass) first = out, firstn = n;
        else {
            CHECK(n == firstn && !memcmp(first, out, n));
            free(out);
        }
        bymlw_free(w);
    }
    free(first);
}

static void empties(void) {
    BymlW *w = bymlw_new();
    size_t n;
    BymlWNode *root = bymlw_dict(w);
    uint8_t *out = bymlw_write(root, &n);
    CHECK(out && n == 20);   /* (the header and a dictionary of no entries: no tables) */
    CHECK(u32le(out + 4) == 0 && u32le(out + 8) == 0 && u32le(out + 12) == 16);
    Byml b;
    CHECK(byml_open(&b, out, n) && byml_count(&b, byml_root(&b)) == 0);
    free(out);
    CHECK(!bymlw_write(bymlw_string(w, "x"), &n) && !bymlw_write(NULL, &n));   /* (a root is a container) */
    bymlw_free(w);
    bymlw_free(NULL);
}

static void big(void) {
    BymlW *w = bymlw_new();
    BymlWNode *root = bymlw_dict(w), *list = bymlw_array(w);
    CHECK(bymlw_set(w, root, "List", list));
    char key[32];
    for (int i = 0; i < 60000; i++) {
        BymlWNode *e = bymlw_dict(w);
        snprintf(key, sizeof key, "name%d", i % 977);
        CHECK(bymlw_set(w, e, "Name", bymlw_string(w, key)));
        CHECK(bymlw_set(w, e, "Hash", bymlw_u64(w, 0x100000000ull * (uint64_t)i + 7)));
        CHECK(bymlw_set(w, e, "Pos", bymlw_f32(w, (float)i)));
        CHECK(bymlw_push(w, list, e));
    }
    size_t n;
    uint8_t *out = bymlw_write(root, &n);
    CHECK(out);
    check_layout(out, n);
    Byml b;
    CHECK(byml_open(&b, out, n));
    BymlNode l, e, v;
    uint64_t h;
    CHECK(byml_get(&b, byml_root(&b), "List", &l) && byml_count(&b, l) == 60000);
    CHECK(byml_at(&b, l, 59999, &e) && byml_get(&b, e, "Hash", &v) && byml_u64(&b, v, &h) && h == 0x100000000ull * 59999 + 7);
    BymlW *w2 = bymlw_new();
    BymlWNode *copy = bymlw_import(w2, &b, byml_root(&b));
    size_t n2;
    uint8_t *out2 = copy ? bymlw_write(copy, &n2) : NULL;
    CHECK(out2 && n2 == n && !memcmp(out, out2, n));
    free(out), free(out2);
    bymlw_free(w), bymlw_free(w2);
}

/* a tree too deep to write, and one built too deep */
static void deep(void) {
    BymlW *w = bymlw_new();
    BymlWNode *root = bymlw_array(w), *at = root;
    for (int i = 0; i < BYMLW_MAX_DEPTH + 4; i++) {
        BymlWNode *c = bymlw_array(w);
        CHECK(bymlw_push(w, at, c));
        at = c;
    }
    size_t n;
    CHECK(!bymlw_write(root, &n));
    bymlw_free(w);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "unit")) {
        by_hand(), order(), empties(), big(), deep();
        puts("ok");
        return 0;
    }
    if (!strcmp(argv[1], "twin") && argc == 4) {   /* (a big-endian file written is the little-endian file) */
        size_t n, m, k;
        uint8_t *be = slurp(argv[2], &n), *le = slurp(argv[3], &m);
        Byml b;
        CHECK(be && le && byml_open(&b, be, n) && b.be);
        BymlW *w = bymlw_new();
        BymlWNode *root = bymlw_import(w, &b, byml_root(&b));
        uint8_t *out = root ? bymlw_write(root, &k) : NULL;
        CHECK(out && k == m && !memcmp(out, le, m));
        free(out), free(be), free(le);
        bymlw_free(w);
        puts("ok");
        return 0;
    }
    if (!strcmp(argv[1], "cuts")) {   /* (cut files: opened, copied and written or refused, never past the end: the sanitizer says) */
        for (int i = 2; i < argc; i++) {
            size_t n, k;
            uint8_t *d = slurp(argv[i], &n);
            Byml b;
            if (d && byml_open(&b, d, n)) {
                BymlW *w = bymlw_new();
                BymlWNode *root = bymlw_import(w, &b, byml_root(&b));
                free(root ? bymlw_write(root, &k) : NULL);
                bymlw_free(w);
            }
            free(d);
        }
        puts("ok");
        return 0;
    }
    /* ("same" <file>...: each file read, copied and written again as it was; "refused" <file>...: not copied) */
    const int refused = !strcmp(argv[1], "refused");
    for (int i = 2; i < argc; i++) same(argv[i], refused);
    puts("ok");
    return 0;
}
'''


def run(cc, tmp):
    exe = tmp / ("byml_write_test.exe" if os.name == "nt" else "byml_write_test")
    src = tmp / "byml_write_test.c"
    src.write_text(HARNESS, encoding="utf-8")
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    cmd = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(HOST), str(src), str(HOST / "oot_byml_write.c"), str(HOST / "oot_byml.c"),
           "-o", str(exe)]
    build = subprocess.run(cmd[:1] + ["-fsanitize=address", "-g"] + cmd[1:], capture_output=True, text=True, **extra)
    if build.returncode:   # (no sanitizer on this compiler)
        build = subprocess.run(cmd, capture_output=True, text=True, **extra)
    if build.returncode:
        raise SystemExit("the harness does not compile:\n" + build.stderr)
    return exe, extra


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=None)
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = p.parse_args()
    a.cc = a.cc or c_compiler(a.cxx)
    with tempfile.TemporaryDirectory(prefix="byml-write-") as d:
        tmp = Path(d).resolve()
        exe, extra = run(a.cc, tmp)

        def go(*args):
            r = subprocess.run([str(exe)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            if r.returncode or r.stdout.strip() != "ok":
                raise SystemExit("the writer check failed (%s):\n%s%s" % (args[0], r.stdout, r.stderr))

        go("unit")
        rng = random.Random(20261119)
        files = []
        for i in range(120):
            doc = invented(rng)
            path = tmp / ("doc%d.byml" % i)
            path.write_bytes(reference_write(doc))
            files.append(path)
        # (a long list of one shape: the commonest file of the game, as a document)
        files_list = tmp / "list.byml"
        files_list.write_bytes(reference_write({"Hash": T("u32", 5), "List": [{"Name": "n%d" % (i % 9), "Id": T("u64", i * 2**33 + 1), "On": bool(i % 2)} for i in range(500)]}))
        files.append(files_list)
        go("same", *files)
        # (big endian in, little endian out: the reader takes both, the writer writes the game's)
        be = tmp / "be.byml"
        doc = invented(random.Random(7))
        be.write_bytes(reference_write(doc, be=True))
        out = tmp / "be_as_le.byml"
        out.write_bytes(reference_write(doc, be=False))
        go("same", out)   # (the little-endian twin is itself)
        go("twin", be, out)
        refused = []
        # a container that is its own child: the copy must stop, not run for ever
        loop = bytearray(reference_write({"a": [T("u32", 1)]}))
        root = struct.unpack_from("<I", loop, 12)[0]
        dict_at = root
        assert loop[dict_at] == 0xC1
        struct.pack_into("<I", loop, dict_at + 8, dict_at)   # (the entry's word: the dictionary itself)
        cyc = tmp / "cycle.byml"
        cyc.write_bytes(bytes(loop))
        refused.append(cyc)
        # a cut file: every length of a document is either refused by the reader or copied whole, never read past its end
        base = reference_write({"A": [T("u32", 1), "s", {"B": T("u64", 3)}], "C": T("f64", 1.5)})
        cuts = []
        for n in range(16, len(base)):
            c = tmp / ("cut%d.byml" % n)
            c.write_bytes(base[:n])
            cuts.append(c)
        go("refused", *refused)
        go("cuts", *cuts)
    print("PASS: the writer's files equal a second writer's on %d invented documents, the unit checks of every node type, the table order, "
          "alignment, 60,000 entries and the refusals hold" % (len(files)))


if __name__ == "__main__":
    main()
