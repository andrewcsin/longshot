"""Game-free: typed patches on parameter keys (host/mod_patch.c, host/byml.c; Modding API spec 6.1, "parameter files: patch
operations on keys"). On made-up BYML documents and patch files (no game data), checks:

- host/byml.c: a document of every node type it reads (dictionaries, arrays, 32- and 64-bit hash maps, strings, binaries,
  bool, int, uint, float, int64, uint64, double, null, a container shared by two parents), little- and big-endian, read and
  written again, means the same (a reader of the test's own); a malformed document is refused with a reason and nothing
  read: cut short, offsets outside it, a key or string outside its table or without its end, a container that holds
  itself, too many nodes, an unknown type, a version it does not read;
- host/mod_patch.c's reader: a patch file that is not one (not JSON, a trailing comma, a key twice, an unknown key, a
  string that is not UTF-8, half a surrogate pair, a NUL, depth past the limit, an op without its value, a remove with
  one, an unknown op or type, a path with an empty part or a bad '~') is refused with where and why;
- the ops: set (keeping the node's type, or the one "type" names), add (a dictionary's new key, an array's index or end, a
  hash map's key), remove; an op whose path is not there or whose value does not fit is left out and said, the others
  apply;
- conflicts, from the ops alone: two mods setting one key to two values, a set under a key another removes; not: the
  same value twice, two appends to one array, a mod's own ops;
- host/mods.c as it is, over a game folder: two mods patching different keys of one loose file both apply; two setting the
  same key are named in the log and on both mods' Mods tab lines, the lower one's value used; a patch of a pack member
  applied in every pack that carries it; a mod lower in the list serving the whole file wins over a patch above it; a
  patch file that is not one is named on its mod's line; a second start makes nothing and reads no file whole.

python -I -B tests/test_mod_patch.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mods_archives as arch  # noqa: E402  (its made-up archives and its build of host/mods.c over folders)

WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_patch: FAIL: " + what)


# ---- made-up BYML: typed scalars, lists (arrays), dicts (dictionaries), Hash32/Hash64 (hash maps)
class T:
    def __init__(self, kind, value):
        self.kind, self.value = kind, value

    def __eq__(self, other):
        return isinstance(other, T) and (self.kind, self.value) == (other.kind, other.value)

    def __repr__(self):
        return "%s(%r)" % (self.kind, self.value)


class Hash32(dict):
    pass


class Hash64(dict):
    pass


def I(v): return T("int", v)              # noqa: E302,E704,E743
def U(v): return T("uint", v)             # noqa: E302,E704
def F(v): return T("float", struct.unpack("<f", struct.pack("<f", v))[0])   # noqa: E302,E704
def I64(v): return T("int64", v)          # noqa: E302,E704
def U64(v): return T("uint64", v)         # noqa: E302,E704
def DBL(v): return T("double", v)         # noqa: E302,E704
def BIN(v): return T("binary", v)         # noqa: E302,E704


CODES = {"int": 0xD1, "uint": 0xD3, "float": 0xD2, "int64": 0xD4, "uint64": 0xD5, "double": 0xD6, "binary": 0xA1}


def byml(root, be=False, version=7, share=None, unsorted=False):
    """a BYML document of root (dict, list, Hash32, Hash64): keys and strings sorted, containers after the tables. share:
    a container written once and referred to from every place it appears (the game's tools share equal containers)"""
    E = ">" if be else "<"
    keys, strs = set(), set()

    def walk(v):
        if isinstance(v, (Hash32, Hash64)):
            for x in v.values():
                walk(x)
        elif isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                walk(x)
        elif isinstance(v, list):
            for x in v:
                walk(x)
        elif isinstance(v, str):
            strs.add(v)
    walk(root)
    keys, strs = sorted(keys, key=lambda s: s.encode()), sorted(strs, key=lambda s: s.encode())
    out = bytearray(16)

    def u24(n):
        return n.to_bytes(3, "big" if be else "little")

    def align(a):
        out.extend(bytes(-len(out) % a))

    def table(items):
        if not items:
            return 0
        align(4)
        at = len(out)
        out.extend(b"\xc2" + u24(len(items)) + bytes(4 * (len(items) + 1)))
        for i, s in enumerate(items):
            struct.pack_into(E + "I", out, at + 4 + 4 * i, len(out) - at)
            out.extend(s.encode() + b"\0")
        struct.pack_into(E + "I", out, at + 4 + 4 * len(items), len(out) - at)
        return at

    kt, st = table(keys), table(strs)
    written = {}

    def value(v):
        if v is None:
            return 0xFF, 0
        if isinstance(v, bool):
            return 0xD0, int(v)
        if isinstance(v, str):
            return 0xA0, strs.index(v)
        if isinstance(v, T):
            if v.kind in ("int", "uint"):
                return CODES[v.kind], v.value & 0xFFFFFFFF
            if v.kind == "float":
                return 0xD2, struct.unpack("<I", struct.pack("<f", v.value))[0]
            align(8 if v.kind != "binary" else 4)
            at = len(out)
            if v.kind == "binary":
                out.extend(struct.pack(E + "I", len(v.value)) + v.value)
            elif v.kind == "double":
                out.extend(struct.pack(E + "d", v.value))
            else:
                out.extend(struct.pack(E + ("q" if v.kind == "int64" else "Q"), v.value))
            return CODES[v.kind], at
        return container(v)

    def container(v):
        if share is not None and v is share and id(v) in written:
            return written[id(v)]
        align(4)
        at = len(out)
        if isinstance(v, (Hash32, Hash64)):
            items = sorted(v.items())
            w = 8 if isinstance(v, Hash32) else 12
            code = 0x20 if isinstance(v, Hash32) else 0x21
            out.extend(bytes([code]) + u24(len(items)) + bytes(w * len(items) + len(items)))
            align(4)
            res = (code, at)
            written[id(v)] = res
            for i, (h, x) in enumerate(items):
                t, word = value(x)
                if w == 8:
                    struct.pack_into(E + "II", out, at + 4 + 8 * i, h, word)
                else:
                    struct.pack_into(E + "QI", out, at + 4 + 12 * i, h, word)
                out[at + 4 + w * len(items) + i] = t
            return res
        if isinstance(v, dict):
            items = sorted(v.items(), key=lambda kv: kv[0].encode(), reverse=unsorted)
            out.extend(b"\xc1" + u24(len(items)) + bytes(8 * len(items)))
            res = (0xC1, at)
            written[id(v)] = res
            for i, (k, x) in enumerate(items):
                t, word = value(x)
                out[at + 4 + 8 * i:at + 8 + 8 * i] = u24(keys.index(k)) + bytes([t])
                struct.pack_into(E + "I", out, at + 8 + 8 * i, word)
            return res
        n = len(v)
        slots = 4 + ((n + 3) & ~3)
        out.extend(b"\xc0" + u24(n) + bytes(slots - 4 + 4 * n))
        res = (0xC0, at)
        written[id(v)] = res
        for i, x in enumerate(v):
            t, word = value(x)
            out[at + 4 + i] = t
            struct.pack_into(E + "I", out, at + slots + 4 * i, word)
        return res

    _, root_at = container(root)
    out[0:2] = b"BY" if be else b"YB"
    struct.pack_into(E + "HIII", out, 2, version, kt, st, root_at)
    return bytes(out)


def read_byml(p):
    """the test's own reader of a BYML document: the tree as byml() takes it"""
    be = p[:2] == b"BY"
    check(p[:2] in (b"BY", b"YB"), "not a BYML document")
    E = ">" if be else "<"
    _, kt, st, root = struct.unpack_from(E + "HIII", p, 2)

    def u24(at):
        return int.from_bytes(p[at:at + 3], "big" if be else "little")

    def table(at):
        if not at:
            return []
        check(p[at] == 0xC2, "a table's type")
        n = u24(at + 1)
        offs = struct.unpack_from(E + "%dI" % (n + 1), p, at + 4)
        names = [p[at + o:p.index(b"\0", at + o)].decode() for o in offs[:n]]
        check(names == sorted(names, key=lambda s: s.encode()) and len(set(names)) == n, "a table is not sorted and unique")
        return names
    keys, strs = table(kt), table(st)

    def value(t, word):
        if t == 0xFF:
            return None
        if t == 0xD0:
            return bool(word)
        if t == 0xA0:
            return strs[word]
        if t == 0xD1:
            return I(struct.unpack("<i", struct.pack("<I", word))[0])
        if t == 0xD3:
            return U(word)
        if t == 0xD2:
            return T("float", struct.unpack("<f", struct.pack("<I", word))[0])
        if t == 0xA1:
            n, = struct.unpack_from(E + "I", p, word)
            return BIN(p[word + 4:word + 4 + n])
        if t in (0xD4, 0xD5, 0xD6):
            check(word % 8 == 0, "a 64-bit value not on 8 bytes")
            return T({0xD4: "int64", 0xD5: "uint64", 0xD6: "double"}[t], struct.unpack_from(E + {0xD4: "q", 0xD5: "Q", 0xD6: "d"}[t], p, word)[0])
        return container(t, word)

    def container(t, at):
        check(p[at] == t and at % 4 == 0, "a container at %d" % at)
        n = u24(at + 1)
        if t == 0xC0:
            slots = 4 + ((n + 3) & ~3)
            return [value(p[at + 4 + i], struct.unpack_from(E + "I", p, at + slots + 4 * i)[0]) for i in range(n)]
        if t == 0xC1:
            out, last = {}, None
            for i in range(n):
                k = keys[u24(at + 4 + 8 * i)]
                check(last is None or k.encode() > last.encode(), "a dictionary's keys are not sorted")
                last = k
                out[k] = value(p[at + 7 + 8 * i], struct.unpack_from(E + "I", p, at + 8 + 8 * i)[0])
            return out
        w = 8 if t == 0x20 else 12
        out = Hash32() if t == 0x20 else Hash64()
        for i in range(n):
            h, word = struct.unpack_from(E + ("II" if w == 8 else "QI"), p, at + 4 + w * i)
            out[h] = value(p[at + 4 + w * n + i], word)
        check(list(out) == sorted(out), "a hash map's keys are not sorted")
        return out
    return container(p[root], root)


# ---- the C side: host/byml.c and host/mod_patch.c alone
HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "byml.h"
#include "mod_patch.h"
static char *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static void save(const char *path, const uint8_t *b, size_t n) {
    FILE *f = fopen(path, "wb");
    fwrite(b, 1, n, f);
    fclose(f);
}
static void conflict(const char *path, int loser, int winner, void *ctx) { (void)ctx; printf("conflict %s %d %d\n", path, loser, winner); }
static void failed(int use, int op, const char *why, void *ctx) { (void)ctx; printf("failed %d %d %s\n", use, op, why); }
int main(int argc, char **argv) {
    if (argc < 4) return 2;
    size_t n = 0;
    char *in = load(argv[2], &n);
    Byml doc;
    const char *why = NULL;
    if (!strcmp(argv[1], "parse")) {   /* parse <patch.json> -: a patch file read */
        ModPatch p;
        char text[256];
        if (mod_patch_parse(in, n, &p, text, sizeof text)) printf("parsed %d\n", p.nops), mod_patch_free(&p);
        else printf("refused %s\n", text);
        return 0;
    }
    if (!byml_read((const uint8_t *)in, n, &doc, &why)) {
        printf("refused %s\n", why);
        return 0;
    }
    ModPatch p[16];
    ModPatchUse uses[16];
    int nuses = 0;
    for (int i = 4; i < argc && nuses < 16; i++) {   /* layer:patch.json */
        size_t len = 0;
        char *text = load(strchr(argv[i], ':') + 1, &len), why_p[256];
        if (!mod_patch_parse(text, len, &p[nuses], why_p, sizeof why_p)) {
            printf("refused %s\n", why_p);
            return 0;
        }
        uses[nuses] = (ModPatchUse){&p[nuses], atoi(argv[i])};
        nuses++;
        free(text);
    }
    printf("conflicts %d\n", mod_patch_conflicts(uses, nuses, conflict, NULL));
    printf("applied %d\n", mod_patch_apply(&doc, uses, nuses, failed, NULL));
    size_t out_n = 0;
    uint8_t *out = byml_write(&doc, &out_n);
    if (!out) return 3;
    save(argv[3], out, out_n);
    printf("written %zu\n", out_n);
    byml_free(&doc);
    for (int i = 0; i < nuses; i++) mod_patch_free(&p[i]);
    free(out), free(in);
    return 0;
}
'''


class Harness:
    def __init__(self, cc, tmp):
        self.tmp = tmp
        (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")
        self.exe = tmp / ("harness.exe" if WINDOWS else "harness")
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "harness.c"),
                        str(ROOT / "host/byml.c"), str(ROOT / "host/mod_patch.c"), "-o", str(self.exe)], check=True)
        self.n = 0

    def run(self, doc, *patches):
        """doc (bytes) with patches [(layer, dict or text)]: {"refused": why} or the lines, the document written"""
        self.n += 1
        src, out = self.tmp / ("in%d" % self.n), self.tmp / ("out%d" % self.n)
        src.write_bytes(doc)
        args = []
        for i, (layer, patch) in enumerate(patches):
            f = self.tmp / ("p%d_%d.json" % (self.n, i))
            f.write_bytes(patch if isinstance(patch, bytes) else json.dumps(patch).encode() if not isinstance(patch, str) else patch.encode())
            args.append("%d:%s" % (layer, f))
        r = subprocess.run([str(self.exe), "apply", str(src), str(out), *args], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the harness failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        res = {"conflicts": [], "failed": [], "lines": r.stdout}
        for line in r.stdout.splitlines():
            w = line.split(" ", 1)
            if w[0] == "refused":
                return {"refused": w[1]}
            if w[0] == "conflict":
                path, lo, win = w[1].rsplit(" ", 2)
                res["conflicts"].append((path, int(lo), int(win)))
            elif w[0] == "failed":
                use, op, why = w[1].split(" ", 2)
                res["failed"].append((int(use), int(op), why))
            elif w[0] == "applied":
                res["applied"] = int(w[1])
            elif w[0] == "conflicts":   # (mod_patch_conflicts' count, beside the "conflict" lines it said)
                res["conflict_count"] = int(w[1])
        res["doc"] = read_byml(out.read_bytes())
        res["raw"] = out.read_bytes()
        return res

    def parse(self, text):
        self.n += 1
        f = self.tmp / ("t%d.json" % self.n)
        f.write_bytes(text if isinstance(text, bytes) else text.encode())
        r = subprocess.run([str(self.exe), "parse", str(f), "-"], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the harness failed on a patch file (exit %d)\n%s" % (r.returncode, r.stderr))
        return r.stdout.strip()


SHARED = {"Name": "shared", "Count": I(2)}
DOC = {
    "Life": I(10), "Speed": F(1.25), "Name": "Octo", "Flag": True, "Mask": U(0xFFFF0000), "Big": I64(-(1 << 40)),
    "Huge": U64((1 << 63) + 5), "Ratio": DBL(0.1), "Blob": BIN(b"\x00\x01\x02"), "Nothing": None,
    "Drops": [{"Name": "Rupee", "Count": I(1)}, {"Name": "Heart", "Count": I(2)}],
    "Map": Hash32({0x10: I(1), 0xABCDEF01: "x"}), "Wide": Hash64({1 << 40: I(5)}),
    "A": SHARED, "B": SHARED, "Empty": [], "EmptyDict": {},
}


def byml_checks(h):
    for be in (False, True):
        doc = byml(DOC, be=be, share=SHARED)
        r = h.run(doc)
        check("refused" not in r and r["applied"] == 0, "a document of every type (%s): %s" % ("big" if be else "little", r))
        check(r["doc"] == DOC, "read and written again, it means something else (%s): %r" % ("big" if be else "little", r["doc"]))
        check(r["raw"][:2] == (b"BY" if be else b"YB") and struct.unpack_from(">H" if be else "<H", r["raw"], 2)[0] == 7,
              "the byte order or the version is not the document's")
    doc = byml(DOC)
    bad = {
        "cut short": doc[:-9],
        "the header only": doc[:16],
        "the root outside": doc[:12] + struct.pack("<I", len(doc) + 4) + doc[16:],
        "a version it does not read": doc[:2] + struct.pack("<H", 9) + doc[4:],
        "not BYML": b"XX" + doc[2:],
    }
    # a key index past the key table: the first dictionary entry's u24
    root, = struct.unpack_from("<I", doc, 12)
    bad["a key outside its table"] = doc[:root + 4] + b"\xff\xff\x00" + doc[root + 7:]
    bad["an unknown type"] = doc[:root + 7] + b"\x99" + doc[root + 8:]
    # a key whose offset is past the file's end, and a string table whose strings have no end (the file ends in it)
    kt, = struct.unpack_from("<I", doc, 4)
    bad["a key outside the file"] = doc[:kt + 4] + struct.pack("<I", len(doc)) + doc[kt + 8:]
    tail = bytearray(b"YB" + struct.pack("<HIII", 7, 0, 16, 0) + b"\xc2" + (1).to_bytes(3, "little") + struct.pack("<II", 12, 15) + b"abc")
    bad["a string without its end"] = bytes(tail)
    # a container that holds itself: an array whose one value is its own offset
    loop = bytearray(byml([[]]))
    inner, = struct.unpack_from("<I", loop, 12)   # the root array, holding an empty array
    struct.pack_into("<I", loop, inner + 8, inner)
    loop[inner + 4] = 0xC0
    bad["a container that holds itself"] = bytes(loop)
    # many references to one container, nested: 2^30 nodes from a few bytes
    fan = bytearray(b"YB" + struct.pack("<HIII", 7, 0, 0, 16))
    for level in range(30):
        at = len(fan)
        nxt = at + 16 if level < 29 else 0
        fan += b"\xc0" + (2).to_bytes(3, "little") + (b"\xc0\xc0\0\0" if nxt else b"\xd1\xd1\0\0") + struct.pack("<II", nxt, nxt)
    bad["too many nodes"] = bytes(fan)
    # one long string referred to many times: each a copy, past the bytes' limit (64 MiB)
    bad["a string referred to past the bytes' limit"] = byml(["x" * 100000] * 700)
    # a dictionary with a key twice (its second entry's key index set to the first's)
    two = bytearray(byml({"a": I(1), "b": I(2)}))
    root, = struct.unpack_from("<I", two, 12)
    two[root + 12:root + 15] = two[root + 4:root + 7]
    bad["a dictionary with a key twice"] = bytes(two)
    for what, data in bad.items():
        r = h.run(data)
        check("refused" in r, "%s: read as a document: %s" % (what, r))
    # a dictionary out of its keys' order, a large one in reverse: read, and written sorted (the test's reader checks it)
    big = {"k%06d" % i: I(i) for i in range(20000)}
    t0 = time.time()
    r = h.run(byml(big, unsorted=True))
    check("refused" not in r and r["doc"] == big and time.time() - t0 < 30, "a dictionary in reverse: %s" % r.get("refused"))
    print("ok: host/byml.c: every type read and written again, both byte orders, a shared container, a dictionary out of order "
          "sorted; %d malformed documents refused" % len(bad))


def parse_checks(h):
    good = '{"target": "A/B.bgyml", "ops": [{"op": "set", "path": "Life", "value": 12}], "description": "x", "$schema": "y"}'
    check(h.parse(good) == "parsed 1", "a good patch file: " + h.parse(good))
    bad = {
        "not JSON": ("{target}", "line 1"),
        "a trailing comma": ('{"target": "a", "ops": [{"op": "remove", "path": "x"},]}', "not a JSON value"),
        "a key twice": ('{"target": "a", "target": "b", "ops": []}', "twice"),
        "an unknown key": ('{"target": "a", "ops": [{"op": "remove", "path": "x"}], "opps": 1}', "opps"),
        "not UTF-8": (b'{"target": "a\xff", "ops": []}', "UTF-8"),
        "half a surrogate pair": ('{"target": "a\\ud800", "ops": []}', "surrogate"),
        "a NUL": ('{"target": "a\\u0000", "ops": []}', "NUL"),
        "too deep": ('{"target": "a", "ops": [{"op": "set", "path": "x", "value": ' + "[" * 70 + "]" * 70 + "}]}", "deep"),
        "no ops": ('{"target": "a", "ops": []}', "ops"),
        "no target": ('{"ops": [{"op": "remove", "path": "x"}]}', "target"),
        "a set without a value": ('{"target": "a", "ops": [{"op": "set", "path": "x"}]}', "op 1: a set op without a value"),
        "a remove with a value": ('{"target": "a", "ops": [{"op": "remove", "path": "x", "value": 1}]}', "op 1: a remove op with a value"),
        "an unknown op": ('{"target": "a", "ops": [{"op": "move", "path": "x"}]}', "move"),
        "an unknown type": ('{"target": "a", "ops": [{"op": "set", "path": "x", "value": 1, "type": "short"}]}', "short"),
        "an empty part": ('{"target": "a", "ops": [{"op": "remove", "path": "x//y"}]}', "empty part"),
        "a bad ~": ('{"target": "a", "ops": [{"op": "remove", "path": "x~2"}]}', "~"),
        "the root": ('{"target": "a", "ops": [{"op": "remove", "path": "/"}]}', "empty"),
        "more after it": ('{"target": "a", "ops": [{"op": "remove", "path": "x"}]} {}', "more after"),
        "a leading 0": ('{"target": "a", "ops": [{"op": "set", "path": "x", "value": 012}]}', "leading 0"),
        "the second op": ('{"target": "a", "ops": [{"op": "remove", "path": "x"}, {"op": "set", "path": "y"}]}', "op 2:"),
    }
    for target in ("../x.bgyml", "/abs.bgyml", "a\\\\b.bgyml", "C:/x.bgyml", "a//b.bgyml", "a/./b.bgyml", "a/b/", "a/../../b.bgyml"):
        bad["the target " + target] = ('{"target": %s, "ops": [{"op": "remove", "path": "x"}]}' % json.dumps(target), "not a path inside the RomFS")
    for what, (text, why) in bad.items():
        got = h.parse(text)
        check(got.startswith("refused") and why in got, "%s: %s (expected %r in the reason)" % (what, got, why))
    # a large patch file that is one: 10,000 ops in just under 1 MiB (each string sized to itself, not to the rest of the file)
    ops = [{"op": "set", "path": "K%05d" % i, "value": "v" * 60} for i in range(10000)]
    text = json.dumps({"target": "A/B.bgyml", "ops": ops}, separators=(",", ":"))
    check(len(text) < (1 << 20) and h.parse(text) == "parsed 10000", "a large patch file: %s" % h.parse(text)[:200])
    print("ok: host/mod_patch.c: a good patch file and a large one read; %d that are not refused with where and why" % len(bad))


def op(o, path, value=None, **more):
    d = {"op": o, "path": path}
    if value is not None or o != "remove":
        d["value"] = value
    d.update(more)
    return d


def patch(*ops, target="X/Doc.game__x.bgyml"):
    return {"target": target, "ops": list(ops)}


def apply_checks(h):
    doc = byml(DOC)
    r = h.run(doc, (0, patch(op("set", "Life", 12), op("set", "Speed", 2), op("set", "Name", "Big Octo"), op("set", "Flag", False),
                             op("set", "Mask", 4294967295), op("set", "Big", -5), op("set", "Ratio", 3),
                             op("set", "Drops/1/Count", 5), op("set", "Map/0x10", 7), op("set", "Wide/1099511627776", 6),
                             op("set", "Life2", 1.5, type="float"), op("add", "Life2", 1.5, type="float"),
                             op("add", "Drops/-", {"Name": "Bomb", "Count": 3}), op("add", "Drops/0", {"Name": "First"}),
                             op("add", "Map/0x20", "new"), op("remove", "Nothing"), op("remove", "Empty"),
                             op("set", "A/Name", "only A"), op("set", "a~1b", 1), op("set", "Life", 2 ** 40), op("set", "Name", 5),
                             op("set", "Speed", "fast"), op("set", "Mask", -1), op("remove", "Drops/9"), op("add", "Life", 1),
                             op("set", "Flag/Inner", 1), op("add", "Map/0x100000000", 1), op("set", "Life", 12.0))))
    want = dict(DOC, Life=I(12), Speed=F(2.0), Name="Big Octo", Flag=False, Mask=U(0xFFFFFFFF), Big=I64(-5), Ratio=DBL(3.0),
                Drops=[{"Name": "First"}, {"Name": "Rupee", "Count": I(1)}, {"Name": "Heart", "Count": I(5)},
                       {"Name": "Bomb", "Count": I(3)}],
                Map=Hash32({0x10: I(7), 0x20: "new", 0xABCDEF01: "x"}), Wide=Hash64({1 << 40: I(6)}), Life2=F(1.5),
                A={"Name": "only A", "Count": I(2)})
    del want["Nothing"], want["Empty"]
    check("refused" not in r and r["doc"] == want, "the ops: %r\nnot %r" % (r.get("doc"), want))
    failed = {(o, why.split(" (")[0]) for _, o, why in r["failed"]}
    check({o for o, _ in failed} == {10, 18, 19, 20, 21, 22, 23, 24, 25, 26}, "the ops left out: %s" % sorted(failed))
    check(r["applied"] == 28 - 10, "applied %s" % r.get("applied"))
    print("ok: host/mod_patch.c: set (its type kept, or named), add (a key, an index, the end, a hash), remove; 10 ops that "
          "do not apply left out and said, the others applied")


def conflict_checks(h):
    doc = byml(DOC)
    r = h.run(doc, (0, patch(op("set", "Life", 20), op("add", "Drops/-", {"Name": "A"}), op("set", "Speed", 3))),
              (1, patch(op("set", "Life", 30), op("add", "Drops/-", {"Name": "B"}), op("set", "Speed", 3))),
              (2, patch(op("remove", "Drops"), op("set", "Name", "two"), op("set", "Name", "three"))))
    check(sorted(r["conflicts"]) == sorted([("Life", 0, 1), ("Drops", 0, 2), ("Drops", 1, 2)]) and r.get("conflict_count") == 3,
          "the conflicts: %s (one key set to two values, a key under one removed; not the same value twice, two appends, a mod's "
          "own ops)" % r["conflicts"])
    check(r["doc"]["Life"] == I(30) and "Drops" not in r["doc"] and r["doc"]["Name"] == "three", "the lower mod's values: %r" % r["doc"])
    print("ok: host/mod_patch.c: conflicts from the ops alone, the lower mod's value used")


# ---- host/mods.c over folders
LOOSE = "Component/Test/Octorok.game__component__Test.bgyml"
MEMBER = "Component/Test/Shared.game__component__Test.bgyml"
PA, PB = "Pack/Actor/Made_Up_A.pack.zs", "Pack/Actor/Made_Up_B.pack.zs"


def mods_checks(built, tmp):
    g = tmp / "game"
    romfs = g / "romfs"
    base = {"Life": I(10), "Speed": F(1.0), "Name": "Octorok", "Drops": [{"Name": "Rupee"}]}
    shared = {"Power": I(3), "Range": F(2.0)}
    arch.put(romfs / LOOSE, byml(base))
    arch.put(romfs / PA, arch.raw_frame(arch.sarc({MEMBER: byml(shared), "Other/A.bin": b"a" * 20})))
    arch.put(romfs / PB, arch.raw_frame(arch.sarc({MEMBER: byml(shared)})))
    arch.put(romfs / arch.TABLE, arch.raw_frame(arch.restbl({LOOSE: 4000, MEMBER: 3000, PA[:-3]: 9000, PB[:-3]: 9000})))
    m = g / "mods"

    def put_patch(mod, name, p):
        arch.put(m / mod / "patches" / name, p.encode() if isinstance(p, str) else json.dumps(p, indent=1).encode())
        (m / mod / "romfs").mkdir(parents=True, exist_ok=True)   # (a mod is still a folder with romfs, exefs or cheats)
    put_patch("01-life", "octorok.json", patch(op("set", "Life", 20), target=LOOSE))
    put_patch("02-speed", "octorok.json", patch(op("set", "Speed", 1.5), target=LOOSE))
    put_patch("03-life-too", "octorok.json", patch(op("set", "Life", 30), op("add", "Drops/-", {"Name": "Bomb"}), target=LOOSE))
    put_patch("04-member", "sub/shared.json", patch(op("set", "Power", 9), target=MEMBER))
    put_patch("05-broken", "bad.json", "{not json")
    shutil.copy2(built, g / built.name)
    exe = g / built.name
    opens = (LOOSE, PA, PB, arch.TABLE)
    served, notes, out, _ = arch.start_in(exe, g, *opens)
    where = served[LOOSE].replace("\\", "/")
    check("/modcache/files/" in where, "the patched file is not served from modcache: %s\n%s" % (where, out))
    got = read_byml(Path(served[LOOSE]).read_bytes())
    check(got == dict(base, Life=I(30), Speed=F(1.5), Drops=[{"Name": "Rupee"}, {"Name": "Bomb"}]),
          "two mods' keys of one file both applied, the lower one's Life: %r" % got)
    check("log: mods: Both 01-life and 03-life-too set Octorok's Life: 03-life-too's is used (patches/octorok.json" in out,
          "the conflict is not named in the log:\n" + out)
    for mod in ("01-life", "03-life-too"):
        check("Both 01-life and 03-life-too set Octorok's Life: 03-life-too's is used" in notes[mod], "%s's line: %s" % (mod, notes[mod]))
    check("Both" not in notes["02-speed"], "02-speed is in no conflict: " + notes["02-speed"])
    for pack in (PA, PB):
        members = {n: d for n, d, _, _ in arch.read_sarc(arch.unframe(Path(served[pack]).read_bytes(), pack), pack)}
        check(read_byml(members[MEMBER]) == dict(shared, Power=I(9)), "%s: the member's patch: %r" % (pack, read_byml(members[MEMBER])))
    check("bad.json" in notes["05-broken"] and "do not apply whole" in notes["05-broken"], "05-broken's line: " + notes["05-broken"])
    check("log: mods: patches/bad.json (05-broken) is not a patch file: line 1" in out, "the broken file is not named:\n" + out)
    print("ok: host/mods.c: two mods' keys of one file both applied, a key two mods set named in the log and on both lines, a "
          "member patched in every pack that carries it, a file that is no patch named")
    # a second start: nothing made, nothing hashed again
    stamps = {p.name: p.stat().st_mtime_ns for p in (g / "modcache").rglob("*") if p.is_file()}
    served2, notes2, out2, _ = arch.start_in(exe, g, *opens)
    check(served2 == served and notes2 == notes and "(0 made now, 3 as made before)" in out2, "a second start:\n" + out2)
    check({p.name: p.stat().st_mtime_ns for p in (g / "modcache").rglob("*") if p.is_file()} == stamps, "a second start wrote modcache")
    # 06-whole, lowest, serves the whole file: the patches above it give way
    arch.put(m / "06-whole/romfs" / LOOSE, byml(dict(base, Life=I(99))))
    served3, notes3, out3, _ = arch.start_in(exe, g, *opens)
    check(arch.same_path(served3[LOOSE], m / "06-whole/romfs" / LOOSE), "the whole file lower in the list: %s" % served3[LOOSE])
    check("serves whole" in notes3["01-life"], "01-life's line with a whole file lower: " + notes3["01-life"])
    check("Both 01-life and 03-life-too set Octorok's Life: 06-whole's whole file is used" in notes3["01-life"],
          "the conflict names the file actually used: " + notes3["01-life"])
    check([p for p in (g / "modcache/files").iterdir() if p.name.endswith(".none")],
          "a file whose patches give way to a whole file has no record that nothing needs making")
    print("ok: host/mods.c: a second start makes nothing; a whole file lower in the list wins over the patches above it, named "
          "in the conflict")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-patch-") as tmp:
        tmp = Path(tmp)
        h = Harness(a.cc, tmp)
        byml_checks(h)
        parse_checks(h)
        apply_checks(h)
        conflict_checks(h)
        if sys.platform == "darwin":
            print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
            return
        (tmp / "fixture").mkdir()
        built = tmp / "fixture" / ("longshot.exe" if WINDOWS else "longshot")
        arch.build_mods(a.cc, tmp / "fixture", built)
        mods_checks(built, tmp)
    print("PASS: typed patches on parameter keys")


if __name__ == "__main__":
    main()
