"""Game-free: an archive several mods have is served as one archive, each file inside it from the mod that changed it
(host/restbl.c restbl_sarc_merge, host/mods.c merge_archives). A mod replaces whole files, and many of the game's files are
SARC archives of hundreds of small files (the actor packs, the layout archives, the text archives): two mods that changed
different files inside one archive both shipped the whole archive, the lowest mod's won and the other's change was lost. On
made-up archives and tables, no game data:

- restbl_sarc_merge alone: copies that changed different members (both served), the same member (the last copy's, said, and
  not said when both made the same change; every copy that lost a change counted), members added, a member the last copy
  leaves out (left out) and one a copy above it leaves out (kept), three copies, a name an archive holds four times (the
  layout archives' shape) and its nodes' order, a member that is an archive itself (taken whole), a name above ASCII,
  copies that give nothing (nothing is made), archives that cannot be read (the game's, a copy's: not a SARC archive, cut
  short, a name that does not end inside it, a member without a name, another hash key, a wrong hash, big-endian), more
  members than an archive can hold, a copy whose members share bytes (never larger than what it is made of), the limit it
  is given, a small archive staying small, and that each member keeps the alignment its own archive gave it, up to 0x2000;
- host/mods.c as it is (Windows' own file calls on Windows, host/posix's on Linux), over game folders of two mods: a member
  name with line breaks that both mods changed is one line in the log and in the record and the game starts; a copy whose
  nodes share one member's bytes makes no archive larger than the copies (the lowest mod's file as before); an archive
  that cannot be written leaves the lowest mod's file and is made at the next start;
- and over a game folder whose archives are compressed with a dictionary of Pack/ZsDic.pack.zs as the game's are (made up
  and trained here; needs the zstandard package, else that part is skipped): three mods with one pack and two with a layout
  and a text archive are served one archive each from modcache/archives with every mod's change in it, the member two mods
  changed is the lower mod's and the log and the Mods tab's line say so, the merged size table has the archive's own entry
  and its members', a file that is no archive and an archive the game lacks stay the lowest mod's, a copy that cannot be
  read keeps the lowest mod's whole file and is named, a second start uses the archive made before, a changed mod file, a
  changed game file and an archive damaged (cut short, or in place without a change of size) make it again, a mod switched
  off or moved in mods.json changes what is in it, and no file of a mod or of the game is written.

python -I -B tests/test_mods_archives.py [--cc gcc]
"""
import argparse
import hashlib
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import mods_build  # noqa: E402  (what a build of host/mods.c links beside it)
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
WINDOWS = os.name == "nt"
TABLE = "System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs"
PACK = "Pack/Actor/Made_Up_A.pack.zs"
LAYOUTS = "UI/Layout2Archive/Made_Up.blarc.zs"
TEXTS = "Mals/XXxx.Made_Up.sarc.zs"
BAD_PACK = "Pack/Actor/Made_Up_C.pack.zs"
NEW_PACK = "Pack/Actor/Made_Up_New.pack.zs"
TEXTURES = "UI/Layout2Archive/Made_Up.bntx.zs"
D = "Component/Test/"

POSIX_PIECES = ["static DWORD error_of(int e) {", "static void slashes(char *dst, size_t cap, const char *src) {",
                "DWORD GetFileAttributesA(LPCSTR name) {",
                "static void filetime_of(FILETIME *ft, struct timespec ts) {",   # (find_next's times)
                "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {",
                "HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {",
                "BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {", "BOOL FindClose(HANDLE h) {",
                "BOOL CreateDirectoryA(LPCSTR name, void *attr) {", "BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {"]


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_archives: FAIL: " + what)


# ---- made-up archives
def name_hash(name, key=0x65):
    h = 0
    for c in name.encode():
        h = (h * key + c) & 0xFFFFFFFF
    return h


def sarc(members, align=8, aligns=None, key=0x65):
    """a SARC archive of {name: bytes} or [(name, bytes)] (a name may come several times), as the game's tools write one:
    the nodes in the order of their names' hashes, a name string a node, each member's offset from the data's start a
    multiple of its alignment (aligns: {name: alignment}, else align)"""
    items = list(members.items()) if isinstance(members, dict) else list(members)
    order = sorted(range(len(items)), key=lambda i: (name_hash(items[i][0], key), i))
    names, nodes, data, name_at, at = [], [], [], 0, 0
    for i in order:
        name, content = items[i]
        pad = -at % (aligns or {}).get(name, align)
        nodes.append(struct.pack("<IIII", name_hash(name, key), 0x01000000 | name_at // 4, at + pad, at + pad + len(content)))
        data.append(bytes(pad) + content)
        at += pad + len(content)
        names.append(name.encode() + bytes(4 - len(name.encode()) % 4))
        name_at += len(names[-1])
    head_rest = b"SFAT" + struct.pack("<HHI", 0x0C, len(items), key) + b"".join(nodes) + b"SFNT" + struct.pack("<HH", 8, 0) + \
        b"".join(names)
    data_at = 0x14 + len(head_rest)
    data_at += -data_at % 8
    body = head_rest + bytes(data_at - 0x14 - len(head_rest)) + b"".join(data)
    return b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, 0x14 + len(body), data_at, 0x100, 0) + body


def read_sarc(p, what):
    """[(name, bytes, offset in the archive, offset in its data)] in the nodes' order, checked as an archive the game reads:
    the header's sizes, the nodes in their hashes' order, each hash its name's, each member inside the archive"""
    check(p[:4] == b"SARC" and struct.unpack_from("<HH", p, 4) == (0x14, 0xFEFF), what + ": not a SARC archive")
    size, data_at, version = struct.unpack_from("<IIH", p, 8)
    check(size == len(p) and version == 0x100, what + ": the header's size or version")
    check(p[0x14:0x18] == b"SFAT" and struct.unpack_from("<H", p, 0x18)[0] == 0x0C, what + ": SFAT")
    count, key = struct.unpack_from("<HI", p, 0x1A)
    names = 0x20 + 16 * count
    check(p[names:names + 4] == b"SFNT" and struct.unpack_from("<H", p, names + 4)[0] == 8 and key == 0x65, what + ": SFNT")
    out, hashes, ends = [], [], 0
    for i in range(count):
        h, attr, lo, hi = struct.unpack_from("<IIII", p, 0x20 + 16 * i)
        s = names + 8 + (attr & 0xFFFFFF) * 4
        check(attr >> 24 == 1 and s < data_at and lo <= hi and data_at + hi <= len(p), what + ": node %d" % i)
        name = p[s:p.index(b"\0", s)].decode()
        check(name_hash(name) == h, what + ": the hash of " + name)
        check(lo >= ends, what + ": the members overlap at " + name)
        ends = hi
        hashes.append(h)
        out.append((name, p[data_at + lo:data_at + hi], data_at + lo, lo))
    check(hashes == sorted(hashes), what + ": the nodes are not in their hashes' order")
    return out


def node_at(arc, name):
    """the offset of name's node in the archive's node table"""
    count, = struct.unpack_from("<H", arc, 0x1A)
    names = 0x20 + 16 * count + 8
    for i in range(count):
        s = names + (struct.unpack_from("<I", arc, 0x20 + 16 * i + 4)[0] & 0xFFFFFF) * 4
        if arc[s:arc.index(b"\0", s)] == name.encode():
            return 0x20 + 16 * i
    raise SystemExit("test_mods_archives: no node " + name)


def shared(members, big, dups):
    """an archive of members in which every name of dups is a node of its own over the bytes of the member `big`: members
    that share one range of the data, which a merge that copies each member out would write once a node"""
    arc = bytearray(sarc(dict(members, **{n: b"" for n in dups})))
    lo_hi = arc[node_at(arc, big) + 8:node_at(arc, big) + 16]
    for n in dups:
        arc[node_at(arc, n) + 8:node_at(arc, n) + 16] = lo_hi
    return bytes(arc)


def unterminated(names):
    """an archive of empty members cut right after the last byte of its last name: that name has no NUL inside the archive"""
    arc = bytearray(sarc({n: b"" for n in names}))
    count, = struct.unpack_from("<H", arc, 0x1A)
    table = 0x20 + 16 * count + 8
    ends = [arc.index(b"\0", table + (struct.unpack_from("<I", arc, 0x20 + 16 * i + 4)[0] & 0xFFFFFF) * 4) for i in range(count)]
    cut = arc[:max(ends)]
    struct.pack_into("<II", cut, 8, len(cut), len(cut))   # (its size, and the data's start: the end, no data)
    return bytes(cut)


def as_dict(nodes, what):
    names = [n[0] for n in nodes]
    check(len(set(names)) == len(names), what + ": a name comes twice")
    return {n[0]: n[1] for n in nodes}


def raw_frame(data):
    """data as a zstd frame of raw blocks, without a dictionary (host/zs.c hos_zs_write's form)"""
    out = bytearray(b"\x28\xb5\x2f\xfd\x80" + bytes([7 << 3]) + struct.pack("<I", len(data)))
    at = 0
    while True:
        k = min(len(data) - at, 131072)
        last = at + k == len(data)
        bh = (k << 3) | (1 if last else 0)
        out += bytes([bh & 0xFF, (bh >> 8) & 0xFF, (bh >> 16) & 0xFF]) + data[at:at + k]
        at += k
        if last:
            return bytes(out)


def unframe(data, what):
    check(data[:6] == b"\x28\xb5\x2f\xfd\x80" + bytes([7 << 3]), what + ": not a frame of raw blocks")
    size, = struct.unpack_from("<I", data, 6)
    out, at = b"", 10
    while True:
        bh = int.from_bytes(data[at:at + 3], "little")
        out += data[at + 3:at + 3 + (bh >> 3)]
        at += 3 + (bh >> 3)
        if bh & 1:
            check(len(out) == size and at == len(data), what + ": the frame's size")
            return out


def restbl(entries):
    hashed = sorted((zlib.crc32(k.encode()), v) for k, v in entries.items())
    return b"RESTBL" + struct.pack("<IIII", 1, 160, len(hashed), 0) + b"".join(struct.pack("<II", h, v) for h, v in hashed)


def table_entries(t):
    _, nh, _ = struct.unpack_from("<III", t, 10)
    return dict(struct.unpack_from("<II", t, 22 + 8 * i) for i in range(nh))


def grow(entry, old, new, byml=True):
    """host/restbl.c restbl_grow: in proportion, never less than the growth, a BYML file at least 8 bytes a byte grown plus
    4 KiB; rounded up to 32"""
    if new <= old:
        return entry
    e = max((entry * new + old - 1) // old, entry + new - old)
    if byml:
        e = max(e, entry + (new - old) * 8 + 4096)
    return (e + 31) & ~31


def estimate_bgyml(size):
    """host/restbl.c restbl_estimate for a .bgyml (factor 10.7, plus 8 KiB, rounded up to 4 KiB)"""
    e = (size * 10700 + 999) // 1000 + 8192
    return (e + 4095) & ~4095


# ---- restbl_sarc_merge alone
ALONE_MAIN = r'''#include <stdio.h>
#include <stdlib.h>
#include "restbl.h"
static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)calloc(1, (size_t)k + 16);   /* (zeros after it: a name read past the end would look ended) */
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static void clash(const char *member, int loser, int winner, void *ctx) { (void)ctx; printf("clash %d %d %s\n", loser, winner, member); }
int main(int argc, char **argv) {   /* out base copy...: the merge (TEST_LIMIT: its limit), its counts, the archive into out */
    if (argc < 4) return 2;
    const size_t limit = getenv("TEST_LIMIT") ? (size_t)strtoull(getenv("TEST_LIMIT"), NULL, 0) : (size_t)256 << 20;
    size_t bn = 0, on = 0;
    uint8_t *bb = load(argv[2], &bn), *ob = NULL;
    static RestblCopy copies[8];
    const int nc = argc - 3;
    if (!bb || nc > 8) return 3;
    for (int i = 0; i < nc; i++)
        if (!(copies[i].p = load(argv[3 + i], &copies[i].n))) return 3;
    int members = -1, bad = -9;
    const int r = restbl_sarc_merge(bb, bn, copies, nc, limit, &ob, &on, &members, &bad, clash, NULL);
    printf("result %d %d %d\n", r, bad, members);
    for (int i = 0; i < nc; i++) printf("copy %d %d %d\n", copies[i].used, copies[i].lost, copies[i].dropped);
    if ((r == RESTBL_MERGED) != (ob != NULL)) return 4;
    if (ob) {
        FILE *f = fopen(argv[1], "wb");
        if (!f || fwrite(ob, 1, on, f) != on || fclose(f)) return 5;
    }
    return 0;
}
'''
MERGED, NOTHING, UNREADABLE, TOO_LARGE = 1, 0, -1, -2


def alone_checks(cc, tmp):
    (tmp / "alone.c").write_text(ALONE_MAIN, encoding="utf-8")
    exe = tmp / ("alone.exe" if WINDOWS else "alone")
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "alone.c"),
                    str(ROOT / "host/restbl.c"), "-o", str(exe)], check=True)

    def run(base, *copies, limit=None):
        """the merge of copies (each the archive's bytes) against base: the result's parts, and the archive's nodes"""
        env = dict(os.environ, TEST_LIMIT=str(limit)) if limit is not None else None
        (tmp / "b").write_bytes(base)
        paths = []
        for i, c in enumerate(copies):
            (tmp / ("c%d" % i)).write_bytes(c)
            paths.append(str(tmp / ("c%d" % i)))
        out_path = tmp / "out"
        if out_path.exists():
            out_path.unlink()
        out = subprocess.run([str(exe), str(out_path), str(tmp / "b"), *paths], env=env, capture_output=True, text=True, timeout=120)
        check(out.returncode == 0, "the restbl_sarc_merge harness failed (exit %d)\n%s%s" % (out.returncode, out.stdout, out.stderr))
        res = {"copies": [], "clashes": []}
        for line in out.stdout.splitlines():
            w = line.split(" ", 3)
            if w[0] == "result":
                res["result"], res["bad"], res["members"] = int(w[1]), int(w[2]), int(w[3])
            elif w[0] == "copy":
                res["copies"].append(tuple(int(x) for x in w[1:]))
            elif w[0] == "clash":
                res["clashes"].append((w[3], int(w[1]), int(w[2])))
        res["raw"] = out_path.read_bytes() if out_path.exists() else None
        res["nodes"] = read_sarc(res["raw"], "the merged archive") if res["raw"] else None
        return res

    base = {"Dir/A.bin": b"a" * 40, "Dir/B.bin": b"b" * 50, "Dir/C.bin": b"c" * 60, "Other/D.txt": b"d" * 7}

    # different members: both changes, the rest the game's; the counts
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"first" * 30})), sarc(dict(base, **{"Dir/B.bin": b"second"})))
    check(r["result"] == MERGED and r["members"] == 4 and r["bad"] == -1, "two copies on different members: %s" % r)
    check(as_dict(r["nodes"], "different members") == dict(base, **{"Dir/A.bin": b"first" * 30, "Dir/B.bin": b"second"}),
          "two copies on different members: the archive's members")
    check(r["copies"] == [(1, 0, 0), (1, 0, 0)] and not r["clashes"], "two copies on different members: the counts %s" % r)

    # the same member: the last copy's, said; the other change of the first copy still served
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"first", "Dir/C.bin": b"first too"})),
            sarc(dict(base, **{"Dir/A.bin": b"second"})))
    check(r["result"] == MERGED and as_dict(r["nodes"], "the same member") ==
          dict(base, **{"Dir/A.bin": b"second", "Dir/C.bin": b"first too"}), "the same member: the last copy's wins it")
    check(r["clashes"] == [("Dir/A.bin", 0, 1)] and r["copies"] == [(1, 1, 0), (1, 0, 0)], "the same member: said %s" % r)

    # the same change in both: no clash
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"same", "Dir/C.bin": b"first"})), sarc(dict(base, **{"Dir/A.bin": b"same"})))
    check(r["result"] == MERGED and not r["clashes"] and r["copies"] == [(1, 0, 0), (1, 0, 0)] and
          as_dict(r["nodes"], "the same change")["Dir/A.bin"] == b"same", "two copies with the same change: %s" % r)

    # members added: each copy's, and the last copy's where both add one name
    r = run(sarc(base), sarc(dict(base, **{"New/One.bin": b"one", "New/Both.bin": b"first"})),
            sarc(dict(base, **{"New/Two.bin": b"two", "New/Both.bin": b"second"})))
    check(r["result"] == MERGED and r["members"] == 7 and as_dict(r["nodes"], "members added") ==
          dict(base, **{"New/One.bin": b"one", "New/Two.bin": b"two", "New/Both.bin": b"second"}), "members added: %s" % r)
    check(r["clashes"] == [("New/Both.bin", 0, 1)] and r["copies"] == [(1, 1, 0), (2, 0, 0)], "members added: the counts %s" % r)

    # left out: by the last copy (gone, also where a copy above changed it: said), by a copy above (kept)
    first = dict(base, **{"Dir/A.bin": b"first", "Dir/C.bin": b"first"})
    del first["Other/D.txt"]
    second = dict(base)
    del second["Dir/C.bin"], second["Dir/B.bin"]
    r = run(sarc(base), sarc(first), sarc(second))
    check(r["result"] == MERGED and as_dict(r["nodes"], "members left out") == {"Dir/A.bin": b"first", "Other/D.txt": b"d" * 7},
          "members left out: %s" % (r["nodes"] and [n[0] for n in r["nodes"]]))
    check(r["clashes"] == [("Dir/C.bin", 0, 1)] and r["copies"] == [(1, 1, 0), (0, 0, 2)] and r["members"] == 2,
          "members left out: the counts %s" % r)

    # three copies: the last of those that changed a member wins it
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"1", "Dir/B.bin": b"1", "Dir/C.bin": b"1"})),
            sarc(dict(base, **{"Dir/B.bin": b"2", "Dir/C.bin": b"2"})), sarc(dict(base, **{"Dir/C.bin": b"3", "Other/D.txt": b"3"})))
    check(r["result"] == MERGED and as_dict(r["nodes"], "three copies") ==
          {"Dir/A.bin": b"1", "Dir/B.bin": b"2", "Dir/C.bin": b"3", "Other/D.txt": b"3"}, "three copies: the members")
    check(r["clashes"] == [("Dir/B.bin", 0, 1), ("Dir/C.bin", 0, 2), ("Dir/C.bin", 1, 2)] and
          r["copies"] == [(1, 2, 0), (1, 1, 0), (2, 0, 0)], "three copies: the counts %s" % r)
    # every copy whose change is not what the archive gets has lost it: two above with the same change, the last with another;
    # and a change the last copy makes too is not lost
    other = sarc(dict(base, **{"Dir/B.bin": b"so that an archive is made"}))
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"same"})), sarc(dict(base, **{"Dir/A.bin": b"same", "Dir/B.bin": b"B"})),
            sarc(dict(base, **{"Dir/A.bin": b"other"})))
    check(r["clashes"] == [("Dir/A.bin", 0, 2), ("Dir/A.bin", 1, 2)] and r["copies"] == [(0, 1, 0), (1, 1, 0), (1, 0, 0)],
          "two copies with one change, a third with another: %s" % {k: r[k] for k in ("clashes", "copies")})
    r = run(sarc(base), sarc(dict(base, **{"Dir/A.bin": b"X"})), sarc(dict(base, **{"Dir/A.bin": b"Y"})), other,
            sarc(dict(base, **{"Dir/A.bin": b"X"})))
    check(r["clashes"] == [("Dir/A.bin", 1, 3)] and r["copies"] == [(0, 0, 0), (0, 1, 0), (1, 0, 0), (1, 0, 0)] and
          as_dict(r["nodes"], "X, Y, X")["Dir/A.bin"] == b"X", "a change the last copy makes too is not lost: %s" %
          {k: r[k] for k in ("clashes", "copies")})

    # a name four times (the layout archives): the four taken together, in their order
    def four(d):
        return [(n, c) for n, c in d.items() for _ in range(4)]
    lay = {"One.buil": b"1" * 33, "Two.buil": b"2" * 44, "Three.buil": b"3" * 55}
    r = run(sarc(four(lay), align=16), sarc(four(dict(lay, **{"One.buil": b"first" * 9, "New.buil": b"new"})), align=16),
            sarc(four(lay)[:-2], align=16))   # (the second copy holds Three twice only: its change)
    names = [n[0] for n in r["nodes"]]
    check(r["result"] == MERGED and r["members"] == 4 and sorted(names) ==
          sorted(["One.buil"] * 4 + ["Two.buil"] * 4 + ["Three.buil"] * 2 + ["New.buil"] * 4), "a name four times: %s" % names)
    check(all(c == {"One.buil": b"first" * 9, "Two.buil": b"2" * 44, "Three.buil": b"3" * 55, "New.buil": b"new"}[n]
              for n, c, _, _ in r["nodes"]) and r["copies"] == [(2, 0, 0), (1, 0, 0)], "a name four times: the bytes, the counts %s" % r)
    # one name's nodes keep their archive's order (here with different bytes each, so that the order shows)
    numbered = lambda d: [(n, c + b"%d" % k) for n, c in d.items() for k in range(4)]   # noqa: E731
    r = run(sarc(numbered(lay), align=16), sarc(numbered(dict(lay, **{"One.buil": b"first"})), align=16),
            sarc(numbered(dict(lay, **{"Two.buil": b"second"})), align=16))
    order = {n: [c for m, c, _, _ in r["nodes"] if m == n] for n in lay}
    check(r["result"] == MERGED and order == {"One.buil": [b"first%d" % k for k in range(4)],
                                              "Two.buil": [b"second%d" % k for k in range(4)],
                                              "Three.buil": [b"3" * 55 + b"%d" % k for k in range(4)]},
          "one name's nodes are not in their archive's order: %s" % order)

    # a member that is an archive itself: taken whole from the last copy that changed it
    inner = {"In/X.bin": b"x", "In/Y.bin": b"y"}
    nest = dict(base, **{"Nested.sarc": sarc(inner)})
    r = run(sarc(nest), sarc(dict(nest, **{"Nested.sarc": sarc(dict(inner, **{"In/X.bin": b"first"})), "Dir/A.bin": b"first"})),
            sarc(dict(nest, **{"Nested.sarc": sarc(dict(inner, **{"In/Y.bin": b"second"}))})))
    got = as_dict(r["nodes"], "a nested archive")
    check(r["result"] == MERGED and got["Nested.sarc"] == sarc(dict(inner, **{"In/Y.bin": b"second"})) and
          got["Dir/A.bin"] == b"first" and r["clashes"] == [("Nested.sarc", 0, 1)], "a member that is an archive: taken whole")

    # nothing of the copies above the last would be in it: nothing is made
    for what, copies in (("a copy as the game's above", [sarc(base), sarc(dict(base, **{"Dir/A.bin": b"second"}))]),
                         ("the one change above taken by the last copy", [sarc(dict(base, **{"Dir/A.bin": b"first"})),
                                                                          sarc(dict(base, **{"Dir/A.bin": b"second"}))]),
                         ("one copy", [sarc(dict(base, **{"Dir/A.bin": b"only"}))])):
        r = run(sarc(base), *copies)
        check(r["result"] == NOTHING and r["raw"] is None, "%s: %s" % (what, r))

    # archives that cannot be read
    good = sarc(dict(base, **{"Dir/A.bin": b"first"}))
    nameless = bytearray(sarc(dict(base, **{"Dir/B.bin": b"second"})))
    nameless[0x20 + 7] = 0   # (the first node's attributes: no name)
    wrong_hash = bytearray(sarc(dict(base, **{"Dir/B.bin": b"second"})))
    wrong_hash[0x20] ^= 1
    added = dict(base, **{"New/N.bin": b"first"})
    added_wrong = bytearray(sarc(added))   # (the hash of the member the copy adds: no node of the game's to compare it with)
    added_wrong[0x20 + 16 * sorted(added, key=name_hash).index("New/N.bin")] ^= 1
    big_endian = bytearray(sarc(dict(base, **{"Dir/B.bin": b"second"})))
    big_endian[6:8] = b"\xfe\xff"
    # a name above ASCII: its hash is not checked against the name (the tools differ), but against the game's for that name
    accent = dict(base, **{"Dir/é.bin": b"e" * 9})
    r = run(sarc(accent), sarc(dict(accent, **{"Dir/é.bin": b"first"})), sarc(dict(accent, **{"Dir/A.bin": b"second"})))
    check(r["result"] == MERGED and as_dict(r["nodes"], "a name above ASCII") ==
          dict(accent, **{"Dir/é.bin": b"first", "Dir/A.bin": b"second"}), "a name above ASCII: %s" % r)
    accent_other = bytearray(sarc(dict(accent, **{"Dir/é.bin": b"first"})))
    accent_other[node_at(accent_other, "Dir/é.bin") + 1] ^= 1   # (hashed another way than the game's copy)
    for what, b, copies, bad in (
            ("a name that does not end inside the archive", sarc({"Dir/A.bin": b"a", "Zz/Last.bin": b"z"}),
             [unterminated(["Dir/A.bin", "Zz/Last.bin"]), sarc({"Dir/A.bin": b"second", "Zz/Last.bin": b"z"})], 0),
            ("a name above ASCII hashed another way than the game's", sarc(accent),
             [bytes(accent_other), sarc(dict(accent, **{"Dir/A.bin": b"second"}))], 0),
            ("the game's is not a SARC archive", b"SARX" + bytes(64), [good, good], -1),
            ("a copy is not a SARC archive", sarc(base), [good, bytes(64)], 1),
            ("a copy cut short", sarc(base), [good[:-30], sarc(dict(base, **{"Dir/B.bin": b"second"}))], 0),
            ("a member without a name", sarc(base), [good, bytes(nameless)], 1),
            ("another hash key", sarc(base), [sarc(dict(base, **{"Dir/A.bin": b"first"}), key=0x66), good], 0),
            ("another hash key, no name of the game's", sarc(base), [sarc({"New/N.bin": b"first"}, key=0x66), good], 0),
            ("a hash that is not its name's", sarc(base), [good, bytes(wrong_hash)], 1),
            ("an added member's hash that is not its name's", sarc(base), [bytes(added_wrong), good], 0),
            ("a big-endian copy", sarc(base), [good, bytes(big_endian)], 1)):
        r = run(b, *copies)
        check(r["result"] == UNREADABLE and r["bad"] == bad and r["raw"] is None, "%s: %s" % (what, r))

    # more members than an archive can hold
    many = {"M/%05d" % i: b"" for i in range(40000)}
    r = run(sarc(many), sarc(dict(many, **{"N/%05d" % i: b"n" for i in range(20000)})),
            sarc(dict(many, **{"P/%05d" % i: b"p" for i in range(20000)})))
    check(r["result"] == TOO_LARGE and r["raw"] is None, "80,000 members: %s" % {k: r[k] for k in ("result", "bad", "members")})

    # never larger than what it is made of: a copy whose 300 extra nodes all name one member's 64 KiB would be written out
    # 300 times (19 MiB of an archive of 70 KB)
    heavy = dict(base, **{"Big.bin": bytes(65536)})
    r = run(sarc(heavy), sarc(dict(heavy, **{"Dir/A.bin": b"first"})), shared(heavy, "Big.bin", ["Dup/%03d" % i for i in range(300)]))
    check(r["result"] == TOO_LARGE and r["raw"] is None, "members that share one range: %s" % {k: r[k] for k in ("result", "bad", "members")})
    # and never over the limit it is given
    two = (sarc(base), sarc(dict(base, **{"Dir/A.bin": b"first" * 30})), sarc(dict(base, **{"Dir/B.bin": b"second"})))
    size = len(run(*two)["raw"])
    check(run(*two, limit=size)["result"] == MERGED and run(*two, limit=size - 1)["result"] == TOO_LARGE,
          "the limit of %d bytes: %s, and of one less: %s" % (size, run(*two, limit=size)["result"], run(*two, limit=size - 1)["result"]))
    # a small archive stays small: one member changed, one added; within 256 bytes of the same members laid out afresh
    one = {"One.bin": b"1" * 600}
    r = run(sarc(one), sarc({"One.bin": b"2" * 600}), sarc(dict(one, **{"Two.bin": b"t" * 50})))
    afresh = len(sarc({"One.bin": b"2" * 600, "Two.bin": b"t" * 50}))
    check(r["result"] == MERGED and len(r["raw"]) <= afresh + 256, "a small archive merged is %d bytes (%d laid out afresh)" %
          (len(r["raw"] or b""), afresh))

    # each member keeps the alignment its own archive gave it, from the archive's start and from its data's start
    def low(v, cap=0x2000):
        return min(v & -v, cap) if v else cap
    tex = {"Tex/Big.bin": b"T" * 300, "Tex/Small.bin": b"s" * 5, "Par/P.bgyml": b"p" * 21, "Par/Q.bgyml": b"q" * 9,
           "Tex/Mid.bin": b"m" * 70}
    aligns = {"Tex/Big.bin": 0x1000, "Tex/Small.bin": 0x100, "Tex/Mid.bin": 0x200}
    b = sarc(tex, aligns=aligns)
    c0 = sarc(dict(tex, **{"Tex/Big.bin": b"U" * 5000, "Par/N.bgyml": b"n" * 3}), aligns=aligns)
    c1 = sarc(dict(tex, **{"Par/Q.bgyml": b"Q" * 77, "Tex/New.bin": b"W" * 100}), aligns={"Tex/New.bin": 0x400})
    r = run(b, c0, c1)
    check(r["result"] == MERGED and r["members"] == 7, "the alignment case: %s" % r)
    places = [{(n, c): (at, rel) for n, c, at, rel in read_sarc(arc, "an archive of the alignment case")} for arc in (b, c0, c1)]
    checked = 0
    for name, content, at, rel in r["nodes"]:   # (a member's own archive: the game's when it is as the game's, else the last copy with it)
        s_at, s_rel = next(p[(name, content)] for p in (places[0], places[2], places[1]) if (name, content) in p)
        check(at % low(s_at) == 0 and (not s_rel or rel % low(s_rel) == 0) and at % 8 == 0,
              "%s is at 0x%x (0x%x in its data): in its own archive at 0x%x (0x%x)" % (name, at, rel, s_at, s_rel))
        checked += low(s_rel) >= 0x100 and s_rel != 0
    check(checked >= 2, "the alignment case has no member aligned to 0x100 or more past its data's start")
    check(dict((n, c) for n, c, _, _ in r["nodes"])["Tex/Big.bin"] == b"U" * 5000, "the alignment case: the bytes")
    check(len(r["raw"]) <= max(len(c0), len(c1)) + 0x2000, "the merged archive's size: %d of %d and %d" % (len(r["raw"]), len(c0), len(c1)))
    # the most a member's alignment counts for is 0x2000: two members 0x4000 apart in their archive lie on multiples of 0x2000
    # in the merged one (not only of 0x1000), and 0x2000 apart (not 0x4000). (The two with the lowest hashes are the small
    # ones, so that neither wide one is the data's first member, whose offset from the data's start says nothing.)
    near_a, near_b, far_a, far_b = sorted(("Cap/%d.bin" % i for i in range(4)), key=name_hash)
    far = {near_a: b"a" * 20, near_b: b"b" * 30, far_a: b"F" * 16, far_b: b"G" * 16}
    wide = {far_a: 0x4000, far_b: 0x4000}
    r = run(sarc(far, aligns=wide), sarc(dict(far, **{near_a: b"first"}), aligns=wide),
            sarc(dict(far, **{near_b: b"second"}), aligns=wide))
    rels = sorted(rel for n, _, _, rel in r["nodes"] if n in wide)
    check(r["result"] == MERGED and all(rel % 0x2000 == 0 for rel in rels) and rels[1] - rels[0] == 0x2000 and rels[1] <= 0x4000,
          "members 0x4000 apart in their archive are at %s in the merged archive's data" % [hex(x) for x in rels])
    print("ok: restbl_sarc_merge: different members, the same member (said), the same change (not said), every copy that "
          "lost a change counted, members added and left out, three copies, a name four times and its nodes' order, a "
          "nested archive whole, names above ASCII, nothing to make, 11 unreadable archives, too many members, members that "
          "share bytes, the limit, a small archive stays small, each member's alignment kept up to 0x2000")


# ---- host/mods.c over folders
MODS_MAIN = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
int64_t hos_now_ns(void) { return 0; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
const char *hos_options_file(void) { return ""; }   /* (host/options_path.c: no settings file, so mods.json is the game folder's) */
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
int hos_romfs_resolve(const char *rel, char *out, size_t cap);
int hos_romfs_file(const char *rel, char *out, size_t cap);
int hos_mods_count(void);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
int main(int argc, char **argv) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    for (int i = 1; i < argc; i++) {
        char out[4096] = "";
        const int r = hos_romfs_resolve(argv[i], out, sizeof out);
        printf("open %s: %s\n", argv[i], r ? out : "(the game's)");
        printf("file %s: %s\n", argv[i], hos_romfs_file(argv[i], out, sizeof out) ? out : "(none)");
    }
    for (int i = 0; i < hos_mods_count(); i++) {
        const char *name, *detail, *note;
        int on;
        if (hos_mod_info(i, &name, &detail, &note, &on)) printf("mod %s: %s\n", name, note);
    }
    return 0;
}
'''
HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n")


def build_mods(cc, tmp, exe, main=MODS_MAIN, extra=()):
    """host/mods.c over folders, with main (C: MODS_MAIN, or a check's own: tests/test_mods_hot.py) and extra flags"""
    src = tmp / "src"
    src.mkdir()
    for f in ("mods.c", "zs.c"):
        (src / f).write_bytes((ROOT / "host" / f).read_bytes())
    (src / "hos.h").write_text(HOS_H, encoding="utf-8")
    (tmp / "main.c").write_text(main, encoding="utf-8")
    sources = [str(src / "mods.c"), str(src / "zs.c"), *mods_build.copy_host(ROOT / "host", src), *mods_build.pure(ROOT / "host"), str(ROOT / "host/restbl.c"),
               str(ROOT / "host/mods_list.c"), str(tmp / "main.c")]
    flags = ["-std=gnu11", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-Wno-comment",
             "-I", str(ROOT / "host"), "-I", str(ZSTD)]
    if not WINDOWS:
        posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
        pieces = [block(posix, m) for m in POSIX_PIECES]
        pieces.insert(1, "static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }\n"
                         "enum { H_THREAD = 0x48540001, H_EVENT, H_SEMA, H_TIMER, H_FILE, H_FIND };\n"
                         "typedef struct { int type; } HObj;\n"
                         "static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && (uintptr_t)h > 0x10000 && "
                         "((HObj *)h)->type == type; }")
        pieces.insert(4, "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;")
        (tmp / "posix.c").write_text("#include <windows.h>\n#include <dirent.h>\n#include <errno.h>\n#include <fnmatch.h>\n"
                                     "#include <limits.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
                                     "#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\nstatic DWORD last_error;\n"
                                     + "\n".join(pieces) + "\nDWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) "
                                     "{ (void)m; return (DWORD)snprintf(out, cap, \"%s\", getenv(\"TEST_GAME_EXE\")); }\n"
                                     "void Sleep(DWORD ms) { usleep(ms * 1000); }\n",   # (host/mods.c waits before it tries a write again)
                                     encoding="utf-8")
        sources.append(str(tmp / "posix.c"))
        flags[1:1] = ["-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")]
    subprocess.run([cc] + flags + list(extra) + sources + [str(ZSTD / f) for f in ZSTD_SOURCES] + ["-o", str(exe)], check=True)


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def write_list(game, mods):
    """the Mods tab's list, mods.json in the game folder (no settings file here): (name, on) in the list's order"""
    entries = [{"id": "local/" + name, "enabled": on} for name, on in mods]
    (game / "mods.json").write_bytes(json.dumps({"mods": entries}, indent=2).encode("utf-8"))


def same_path(served, path):
    """a path the fixture printed (host/mods.c joins a mod's paths with backslashes, on Linux too) against one of the test's"""
    return served.replace("\\", "/") == str(path).replace("\\", "/")


def line_of(out, start):
    """the log's line that starts with start"""
    lines = [line for line in out.splitlines() if line.startswith("log: " + start)]
    check(len(lines) == 1, "%d lines of the log start with %r:\n%s" % (len(lines), start, out))
    return lines[0]


def path_hash(rel):
    """the 16 hex digits host/mods.c names a path's archive by in modcache/archives (FNV-1a of the path in lower case)"""
    h = 0xCBF29CE484222325
    for c in rel.lower().encode():
        h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return "%016x" % h


def tree(top):
    """{path: sha256} of every file under top"""
    return {str(p.relative_to(top)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(top.rglob("*")) if p.is_file()}


def start_in(exe, game, *opens):
    """a start of the game in a game folder: {path: what is served for it}, the Mods tab's notes {mod: note}, the log,
    {path: what hos_romfs_file gives for it}"""
    env = dict(os.environ, HOS_MODS=str(game / "mods"), TEST_ROMFS=str(game / "romfs"), TEST_GAME_EXE=str(exe))
    r = subprocess.run([str(exe), *opens], env=env, cwd=game, capture_output=True, text=True, timeout=120)
    check(r.returncode == 0, "the mods fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
    served, notes, files = {}, {}, {}
    for line in r.stdout.splitlines():
        if line.startswith(("open ", "file ")):
            rel, _, where = line[5:].partition(": ")
            (served if line.startswith("open ") else files)[rel] = where
        elif line.startswith("mod "):
            name, _, note = line[4:].partition(": ")
            notes[name] = note
    return served, notes, r.stdout, files


def merged(served, rel, what):
    """the archive served for rel, which has to be one of modcache/archives: its nodes"""
    where = served[rel].replace("\\", "/")
    check("/modcache/archives/" in where and where.endswith("-" + rel.rsplit("/", 1)[1]), "%s: %s is served %s" % (what, rel, where))
    return read_sarc(unframe(Path(served[rel]).read_bytes(), what), what)


def mods_checks(built, tmp, zstandard):
    game = tmp / "game"
    exe = game / built.name
    game.mkdir(parents=True)
    shutil.copy2(built, exe)
    # a dictionary trained on made-up text, in Pack/ZsDic.pack.zs as the game keeps its own (a SARC in a frame without one)
    rnd = random.Random(11)
    words = [bytes(rnd.choice(b"abcdefghijklmnop") for _ in range(rnd.randint(3, 9))) for _ in range(60)]
    samples = [b" ".join(rnd.choice(words) for _ in range(rnd.randint(40, 200))) for _ in range(400)]
    zdict = zstandard.train_dictionary(4096, samples)
    check(zdict.dict_id() != 0, "the trained dictionary has no id")
    packer = zstandard.ZstdCompressor(level=3, dict_data=zdict)
    pack = lambda files, **kw: packer.compress(sarc(files, **kw))   # noqa: E731
    text = lambda n, salt=0: (b" ".join(words[salt:] + words[:salt]) * (n // 100 + 1))[:n]   # noqa: E731
    four = lambda d: [(n, c) for n, c in d.items() for _ in range(4)]   # noqa: E731
    romfs = game / "romfs"
    put(romfs / "Pack/ZsDic.pack.zs", raw_frame(sarc({"zs.zsdic": zdict.as_bytes()})))
    members = {D + "Grown.bgyml": text(152), D + "Two.bgyml": text(100), D + "Shared.bgyml": text(80), D + "Third.bgyml": text(60),
               D + "Same.bgyml": text(50)}
    layouts = {"One_00.buil": text(300, 1), "Two_00.buil": text(400, 2), "Three_00.buil": text(500, 3)}
    texts = {"Msg/A.msbt": text(90, 4), "Msg/B.msbt": text(70, 5)}
    bad = {D + "Bad.bgyml": text(100)}
    put(romfs / PACK, pack(members))
    put(romfs / LAYOUTS, pack(four(layouts), align=16))
    put(romfs / TEXTS, raw_frame(sarc(texts, align=16)))   # (an archive in a frame without a dictionary)
    put(romfs / BAD_PACK, pack(bad))
    put(romfs / TEXTURES, raw_frame(b"BNTX" + text(600)))
    game_table = {D + "Grown.bgyml": 5352, D + "Two.bgyml": 5500, D + "Shared.bgyml": 5400, D + "Third.bgyml": 5300,
                  D + "Same.bgyml": 5200, D + "Bad.bgyml": 5700, PACK[:-3]: 40000, LAYOUTS[:-3]: 20000, TEXTS[:-3]: 3000,
                  BAD_PACK[:-3]: 20000, TEXTURES[:-3]: 9000}
    put(romfs / TABLE, raw_frame(restbl(game_table)))
    m = game / "mods"
    # 01: grows Grown, changes Shared; a layout changed and one added; a text; the textures; a new pack; the pack 02 spoils
    put(m / "01-first/romfs" / PACK, pack(dict(members, **{D + "Grown.bgyml": text(400), D + "Shared.bgyml": text(80, 7)})))
    put(m / "01-first/romfs" / LAYOUTS, pack(four(dict(layouts, **{"One_00.buil": text(350, 8), "New_00.buil": text(200, 9)})), align=16))
    put(m / "01-first/romfs" / TEXTS, raw_frame(sarc(dict(texts, **{"Msg/A.msbt": text(95, 6)}), align=16)))
    put(m / "01-first/romfs" / TEXTURES, raw_frame(b"BNTX" + text(700, 1)))
    put(m / "01-first/romfs" / NEW_PACK, pack({D + "New.bgyml": text(10)}))
    put(m / "01-first/romfs" / BAD_PACK, pack(dict(bad, **{D + "Bad.bgyml": text(300)})))
    # 02: grows Two, changes Shared another way; another layout; another text; the textures; the new pack; a pack whose
    # frame names a dictionary the game does not have
    put(m / "02-second/romfs" / PACK, pack(dict(members, **{D + "Two.bgyml": text(900), D + "Shared.bgyml": text(80, 12)})))
    put(m / "02-second/romfs" / LAYOUTS, pack(four(dict(layouts, **{"Two_00.buil": text(450, 10)})), align=16))
    put(m / "02-second/romfs" / TEXTS, raw_frame(sarc(dict(texts, **{"Msg/B.msbt": text(75, 13)}), align=16)))
    put(m / "02-second/romfs" / TEXTURES, raw_frame(b"BNTX" + text(800, 2)))
    put(m / "02-second/romfs" / NEW_PACK, pack({D + "Newer.bgyml": text(10)}))
    other = zstandard.train_dictionary(4096, samples[::-1], dict_id=0x5EED)
    put(m / "02-second/romfs" / BAD_PACK, zstandard.ZstdCompressor(level=3, dict_data=other).compress(
        sarc(dict(bad, **{D + "Bad.bgyml": text(800)}))))
    # 03: the pack only: changes Third, adds a member
    put(m / "03-third/romfs" / PACK, pack(dict(members, **{D + "Third.bgyml": text(60, 14), D + "Added.bgyml": text(120)})))
    before = (tree(m), tree(romfs))

    def start(*opens):
        return start_in(exe, game, *opens)[:3]

    opens = (PACK, LAYOUTS, TEXTS, TEXTURES, BAD_PACK, NEW_PACK, TABLE)
    served, notes, out, files = start_in(exe, game, *opens)
    check(all(files[rel] == served[rel] for rel in opens if rel != TABLE) and files[TABLE] == "(none)",
          "hos_romfs_file gives another file than is served: %s" % files)
    check(not [f.name for f in (game / "modcache/archives").iterdir() if f.name.endswith(".new")],
          "a half-written file is left in modcache/archives")
    # the pack of three mods: each one's change, the lower mod's where two changed one member
    got = as_dict(merged(served, PACK, "the pack"), "the pack")
    want = dict(members, **{D + "Grown.bgyml": text(400), D + "Two.bgyml": text(900), D + "Shared.bgyml": text(80, 12),
                            D + "Third.bgyml": text(60, 14), D + "Added.bgyml": text(120)})
    check(got == want, "the pack of three mods: %s differ" % sorted(k for k in set(got) | set(want) if got.get(k) != want.get(k)))
    check("log: mods: %s: %sShared.bgyml is changed by both 01-first and 02-second: 02-second's is used (lower in the list)" % (PACK, D)
          in out, "the member two mods changed is not named:\n" + out)
    check("log: mods: %s: 3 mods' copies served as one archive" % PACK in out and "(1 of 01-first, 2 of 02-second, 2 of 03-third); "
          "6 files in it, made now" in out, "the pack's log line:\n" + out)
    # the layouts: every name four times, each mod's change, the added layout
    nodes = merged(served, LAYOUTS, "the layouts")
    want = dict(layouts, **{"One_00.buil": text(350, 8), "Two_00.buil": text(450, 10), "New_00.buil": text(200, 9)})
    check(sorted(n[0] for n in nodes) == sorted(list(want) * 4) and all(c == want[n] for n, c, _, _ in nodes),
          "the layouts of two mods: %s" % sorted(n[0] for n in nodes))
    check(all(at % 16 == 0 for _, _, at, _ in nodes), "the layouts keep their alignment of 16")
    # the texts (frames without a dictionary)
    check(as_dict(merged(served, TEXTS, "the texts"), "the texts") == {"Msg/A.msbt": text(95, 6), "Msg/B.msbt": text(75, 13)},
          "the texts of two mods")
    # a file that is no archive, an archive the game lacks: the lowest mod's own, as before
    for rel, why in ((TEXTURES, "a file that is no archive"), (NEW_PACK, "an archive the game lacks")):
        check(same_path(served[rel], m / "02-second/romfs" / rel), "%s: %s is served %s" % (why, rel, served[rel]))
    # a copy that cannot be read: the lowest mod's whole file, named
    check(same_path(served[BAD_PACK], m / "02-second/romfs" / BAD_PACK), "the pack with an unreadable copy is served %s" % served[BAD_PACK])
    check("log: mods: %s: 02-second's copy cannot be decompressed (its frame gives no size, names a dictionary the game does not "
          "have, or holds too much): the copies are not made one, 02-second's whole file is served" % BAD_PACK in out,
          "the unreadable copy is not named:\n" + out)
    check("log: mods: archives several mods have: 3 served as one archive of the mods' copies (0 as made before), 1 as the lowest "
          "mod's own file (1 of them: a copy cannot be read)" in out, "the log's count:\n" + out)
    # the Mods tab's lines: what is merged, what a lower mod takes inside it, what is still taken whole
    check(notes["01-first"] == "3 of its files are taken by a mod lower in the list. 3 of its archives are served as one with other "
          "mods' copies. 1 file inside them is taken by a mod lower in the list.", "01-first's line: " + notes["01-first"])
    check(notes["02-second"] == "3 of its archives are served as one with other mods' copies.", "02-second's line: " + notes["02-second"])
    check(notes["03-third"] == "1 of its archives is served as one with other mods' copies.", "03-third's line: " + notes["03-third"])
    # the size table: the archives' own entries by what is served, the pack's members from every mod
    check("/modcache/rsizetable.zs" in served[TABLE].replace("\\", "/"), "the merged table is not served:\n" + out)
    t = table_entries(unframe(Path(served[TABLE]).read_bytes(), "the table"))
    e = lambda k: t.get(zlib.crc32(k.encode()), 0)   # noqa: E731
    size = lambda rel: len(unframe(Path(served[rel]).read_bytes(), rel))   # noqa: E731
    check(e(D + "Grown.bgyml") == grow(5352, 152, 400), "Grown, from 01-first's copy: %d" % e(D + "Grown.bgyml"))
    check(e(D + "Two.bgyml") == grow(5500, 100, 900), "Two, from 02-second's copy: %d" % e(D + "Two.bgyml"))
    check(e(D + "Added.bgyml") == estimate_bgyml(120), "Added, from 03-third's copy: %d" % e(D + "Added.bgyml"))
    check(e(D + "Shared.bgyml") == 5400 and e(D + "Same.bgyml") == 5200, "members that did not grow keep their entries")
    check(e(D + "Bad.bgyml") == 5700, "the pack that cannot be read: %d" % e(D + "Bad.bgyml"))
    for rel, entry, plain in ((PACK, 40000, len(sarc(members))), (LAYOUTS, 20000, len(sarc(four(layouts), align=16))),
                              (TEXTS, 3000, len(sarc(texts, align=16)))):
        check(size(rel) > plain and e(rel[:-3]) == grow(entry, plain, size(rel), byml=False),
              "%s's own entry: %d for %d bytes (the game's %d for %d)" % (rel, e(rel[:-3]), size(rel), entry, plain))
    first_files = {rel: Path(served[rel]).read_bytes() for rel in (PACK, LAYOUTS, TEXTS)}
    stamps = {rel: Path(served[rel]).stat().st_mtime_ns for rel in (PACK, LAYOUTS, TEXTS)}
    print("ok: host/mods.c: a pack of three mods, layouts (each four times) and texts of two served as one archive each; the "
          "member two mods changed is the lower mod's, said in the log and on the Mods tab; the size table's entries; no "
          "merge for a file that is no archive, an archive the game lacks, a copy that cannot be read")

    # a second start: the archives made before, not written again; the same lines
    served2, notes2, out2 = start(*opens)
    check(served2 == served and notes2 == notes, "a second start serves something else:\n" + out2)
    check("3 served as one archive of the mods' copies (3 as made before)" in out2 and "made now" not in out2 and
          "02-second's is used (lower in the list)" in out2, "a second start does not use the archives made before:\n" + out2)
    check(all(Path(served[rel]).stat().st_mtime_ns == stamps[rel] and Path(served[rel]).read_bytes() == first_files[rel]
              for rel in stamps), "a second start wrote the archives again")
    check((tree(m), tree(romfs)) == before, "two starts changed a file of a mod or of the game")
    # a mod's file changed: its archive made again, the others not
    put(m / "01-first/romfs" / TEXTS, raw_frame(sarc(dict(texts, **{"Msg/A.msbt": text(95, 15)}), align=16)))
    before = (tree(m), tree(romfs))
    served3, _, out3 = start(*opens)
    check(as_dict(merged(served3, TEXTS, "the texts"), "the texts") == {"Msg/A.msbt": text(95, 15), "Msg/B.msbt": text(75, 13)} and
          "(2 as made before)" in out3 and line_of(out3, "mods: %s: 2 mods' copies served as one archive" % TEXTS).endswith("made now")
          and line_of(out3, "mods: %s: 3 mods' copies served as one archive" % PACK).endswith("as made before"),
          "a changed mod file: its archive is not made again, or another is:\n" + out3)
    # an archive made before that is damaged (cut short): made again
    Path(served[PACK]).write_bytes(first_files[PACK][:-100])
    served4, _, out4 = start(*opens)
    check(Path(served4[PACK]).read_bytes() == first_files[PACK] and "(2 as made before)" in out4,
          "a damaged archive is not made again:\n" + out4)
    # and one damaged without a change of its size (40 bytes of its node table): made again too
    spoiled = bytearray(first_files[LAYOUTS])
    spoiled[60:100] = b"\xaa" * 40
    Path(served[LAYOUTS]).write_bytes(spoiled)
    served4, _, out4 = start(*opens)
    check(Path(served4[LAYOUTS]).read_bytes() == first_files[LAYOUTS] and "(2 as made before)" in out4 and
          line_of(out4, "mods: %s: 2 mods' copies served as one archive" % LAYOUTS).endswith("made now"),
          "an archive damaged in place is served again:\n" + out4)
    # a mod switched off (the Mods tab's file): its changes are in no archive; the layouts and texts have one mod left
    write_list(game, [("01-first", True), ("02-second", False), ("03-third", True)])
    served5, notes5, out5 = start(*opens)
    got = as_dict(merged(served5, PACK, "the pack without 02-second"), "the pack without 02-second")
    check(got == dict(members, **{D + "Grown.bgyml": text(400), D + "Shared.bgyml": text(80, 7), D + "Third.bgyml": text(60, 14),
                                  D + "Added.bgyml": text(120)}), "a mod switched off: its changes are still in the pack")
    check(same_path(served5[LAYOUTS], m / "01-first/romfs" / LAYOUTS) and same_path(served5[TEXTS], m / "01-first/romfs" / TEXTS),
          "a mod switched off: %s, %s" % (served5[LAYOUTS], served5[TEXTS]))
    check(notes5["01-first"] == "1 of its archives is served as one with other mods' copies." and "is changed by both" not in out5,
          "a mod switched off: 01-first's line: %s\n%s" % (notes5["01-first"], out5))
    t = table_entries(unframe(Path(served5[TABLE]).read_bytes(), "the table"))
    check(t.get(zlib.crc32((D + "Two.bgyml").encode())) == 5500, "a mod switched off: Two's entry is still raised")
    # the order changed: the mod now lowest wins the member two changed
    write_list(game, [("03-third", True), ("02-second", True), ("01-first", True)])
    served6, notes6, out6 = start(*opens)
    got = as_dict(merged(served6, PACK, "the pack, 01-first lowest"), "the pack, 01-first lowest")
    check(got[D + "Shared.bgyml"] == text(80, 7) and got[D + "Two.bgyml"] == text(900) and got[D + "Third.bgyml"] == text(60, 14),
          "the order changed: the pack's members")
    check("Shared.bgyml is changed by both 02-second and 01-first: 01-first's is used (lower in the list)" in out6 and
          notes6["02-second"].endswith("1 file inside them is taken by a mod lower in the list."),
          "the order changed: %s\n%s" % (notes6["02-second"], out6))
    check(same_path(served6[BAD_PACK], m / "01-first/romfs" / BAD_PACK) and
          "02-second's copy cannot be decompressed" in out6 and "the copies are not made one, 01-first's whole file is served" in out6,
          "the order changed: the pack with an unreadable copy:\n" + out6)
    check((tree(m), tree(romfs)) == before, "a start changed a file of a mod or of the game")
    # the game's own file changed (an update): the archive made of it is made again, the others are not. Here the game gains
    # a text neither mod has: the lowest mod leaves it out, so it is left out
    put(romfs / TEXTS, raw_frame(sarc(dict(texts, **{"Msg/C.msbt": text(40, 20)}), align=16)))
    before = (tree(m), tree(romfs))
    served7, _, out7 = start(*opens)
    line = line_of(out7, "mods: %s: 2 mods' copies served as one archive" % TEXTS)
    check(line.endswith("made now") and "some of the game's left out as the lowest mod has it" in line and
          line_of(out7, "mods: %s: 3 mods' copies served as one archive" % PACK).endswith("as made before") and
          as_dict(merged(served7, TEXTS, "the texts"), "the texts") == {"Msg/A.msbt": text(95, 15), "Msg/B.msbt": text(75, 13)},
          "the game's file changed: the archive is not made again:\n" + out7)
    check((tree(m), tree(romfs)) == before, "a start changed a file of a mod or of the game")
    print("ok: host/mods.c: a second start uses the archives made before; a changed mod file, a changed game file and an "
          "archive damaged (cut, or in place) make one again; a mod switched off and a changed order change what is in it; "
          "the mods' and the game's files untouched")

# ---- game folders of their own (frames without a dictionary): what a mod's file must not be able to do
SMALL = {D + "X.bgyml": b"x" * 40, D + "Y.bgyml": b"y" * 50}


def fresh(built, tmp, name, game_pack, first, second):
    """a game folder whose pack two mods have, 01-up above 02-low: the folder, its executable"""
    g = tmp / name
    put(g / "romfs" / PACK, raw_frame(game_pack))
    put(g / "mods/01-up/romfs" / PACK, raw_frame(first))
    put(g / "mods/02-low/romfs" / PACK, raw_frame(second))
    shutil.copy2(built, g / built.name)
    return g, g / built.name


def names_check(built, tmp):
    """a member's name with line breaks, changed by both mods: the game starts (the log used to read the copies' numbers
    back out of text with the name in it, and took a line of the name for one of its own: a read outside its array), the
    name is one line in the log and in the record, and the record still fits at the next start"""
    evil = "Evil\nclash 7 1 x\ncopy 5 5 5"
    g, x = fresh(built, tmp, "names", sarc(SMALL), sarc(dict(SMALL, **{D + "X.bgyml": b"X" * 40, evil: b"one"})),
                 sarc(dict(SMALL, **{evil: b"two two"})))
    for again in (0, 1):
        served, notes, out, _ = start_in(x, g, PACK)
        got = as_dict(merged(served, PACK, "the pack with a line break in a name"), "the pack with a line break in a name")
        check(got == dict(SMALL, **{D + "X.bgyml": b"X" * 40, evil: b"two two"}), "a name with line breaks: the pack's members")
        check("log: mods: %s: Evil?clash 7 1 x?copy 5 5 5 is changed by both 01-up and 02-low: 02-low's is used (lower in the list)" % PACK
              in out and not [line for line in out.splitlines() if line.startswith(("clash ", "copy "))] and
              line_of(out, "mods: %s: 2 mods' copies served as one archive" % PACK).endswith("as made before" if again else "made now"),
              "a name with line breaks, start %d:\n%s" % (again + 1, out))
        record = Path(served[PACK] + ".txt").read_text(encoding="utf-8").splitlines()
        check(len([line for line in record if line.startswith("copy ")]) == 2 and
              [line for line in record if line.startswith("clash ")] == ["clash 0 1 Evil?clash 7 1 x?copy 5 5 5"],
              "a name with line breaks makes lines of its own in the record: %s" % record)


def shared_bytes_check(built, tmp):
    """a copy whose 300 extra nodes all name one member's 64 KiB (a file of a few KB): no archive of 19 MiB is made of it
    in modcache, the lowest mod's own file is served and sized as before"""
    heavy = dict(SMALL, **{D + "Big.bgyml": bytes(65536)})
    g, x = fresh(built, tmp, "shared", sarc(heavy), sarc(dict(heavy, **{D + "X.bgyml": b"X" * 40})),
                 shared(heavy, D + "Big.bgyml", [D + "Dup%03d.bgyml" % i for i in range(300)]))
    served, notes, out, _ = start_in(x, g, PACK)
    made = sum(f.stat().st_size for f in (g / "modcache").rglob("*") if f.is_file()) if (g / "modcache").exists() else 0
    check(same_path(served[PACK], g / "mods/02-low/romfs" / PACK) and made < 4096 and
          "log: mods: %s: one archive of the mods' copies would be too large" % PACK in out and
          "02-low's whole file is served" in out and notes["01-up"] == "1 of its files are taken by a mod lower in the list.",
          "members that share bytes: %s, %d bytes in modcache\n%s" % (served[PACK], made, out))


def unwritable_check(built, tmp):
    """the archive cannot be written (a folder is where it goes): the lowest mod's file, and no record that says the archive
    is not needed: the next start, with the folder gone, makes it"""
    g, x = fresh(built, tmp, "unwritable", sarc(SMALL), sarc(dict(SMALL, **{D + "X.bgyml": b"X" * 40})),
                 sarc(dict(SMALL, **{D + "Y.bgyml": b"Y" * 50})))
    blocked = g / "modcache/archives" / ("%s-%s" % (path_hash(PACK), PACK.rsplit("/", 1)[1]))
    blocked.mkdir(parents=True)
    served, notes, out, _ = start_in(x, g, PACK)
    check(same_path(served[PACK], g / "mods/02-low/romfs" / PACK) and "log: mods: cannot write " in out and
          not Path(str(blocked) + ".txt").exists(), "an archive that cannot be written: %s\n%s" % (served[PACK], out))
    blocked.rmdir()
    served, notes, out, _ = start_in(x, g, PACK)
    check(as_dict(merged(served, PACK, "the pack, writable again"), "the pack, writable again") ==
          {D + "X.bgyml": b"X" * 40, D + "Y.bgyml": b"Y" * 50} and "made now" in out, "the archive is not made once it can be:\n" + out)


def hostile_checks(built, tmp):
    names_check(built, tmp)
    shared_bytes_check(built, tmp)
    unwritable_check(built, tmp)
    print("ok: host/mods.c: a member name with line breaks is one line in the log and the record; members that share bytes "
          "make no archive larger than the copies; an archive that cannot be written leaves the lowest mod's file and is made "
          "at the next start")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mods-archives-") as tmp:
        tmp = Path(tmp)
        alone_checks(a.cc, tmp)
        if sys.platform == "darwin":
            print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
            return
        (tmp / "fixture").mkdir()
        built = tmp / "fixture" / ("longshot.exe" if WINDOWS else "longshot")
        build_mods(a.cc, tmp / "fixture", built)
        hostile_checks(built, tmp / "hostile")
        try:
            import zstandard
        except ImportError:
            print("SKIP: host/mods.c over dictionary-compressed archives needs the zstandard package (a dictionary like the game's)")
            return
        mods_checks(built, tmp / "mods", zstandard)
    print("PASS: an archive several mods have, served as one")


if __name__ == "__main__":
    main()
