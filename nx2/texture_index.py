"""(longshot) The texture index: which of the game's textures is which, made from the player's own RomFS at build time, so a
texture pack can name the game's textures and the renderer can know them when they are uploaded (the Modding API spec's 6.3,
docs/modding/textures.md, docs/dev/reference/architecture.md#texture-packs-replace-at-upload).

    python -I nx2/texture_index.py --romfs <romfs> --out <game folder>            (make_game.py runs it)
    python -I nx2/texture_index.py --list <game folder> [--match <text>]          (a pack's author: the names to use)
    python -I nx2/texture_index.py --check-log <log> [<log>] --index <game folder> --romfs <romfs>   (spike S5's check)

A texture in the renderer has no name and no stable place: it is a GPU address and a descriptor, and the game moves its
textures (host/oot_tex_compact.h). What it does have is its bytes. Each texture of the game is a BRTI in a .bntx.zs file
(21,658 files, nearly all one texture each, under Tex/), and its data is the texture's storage as the game uploads it. So the
index lists, for every BRTI of every **/*.bntx.zs, the file, the texture's name, its BNTX format, size and level count, where its
data starts in the decompressed file, how many bytes it is (the BRTI's image size), and a signature of those bytes: the
renderer's cheap one (gpu/vk/texture_ahead.h signature, with the shape left out: 0, 0, 0, 0, 0, size), eight runs of 64
bytes spread over the data. The renderer takes a texture pack's textures by that signature first and checks a candidate with
the full XXH64 the ASTC upload already computes (gpu/vk/astc_reuse.h Hasher, 64 MB chunks, each seeded with h ^ n), which
host/texture_packs.c computes for the textures a pack replaces only, from the file the game is served. This file computes no
XXH64 for the whole game: in Python it would add minutes to every build (about 20 GB of texture data), and the build has no
XXH64 module; xxh64() and full_hash() below are the reference the checks and --check-log use.

UNVERIFIED (spike S5's key assumption): that a BRTI's data, image-size bytes from its data offset, is exactly the storage the
game uploads, L.size bytes from the texture's GPU address (host/nvn_layout.c), tail and level padding included. host/
nvn_layout.c's level sizes add up to the BRTI's image size for the files looked at by hand, but no game run has compared
them. --check-log settles it: run the game twice with RX_VK_LOG_TEX_HASH=1 in one area, and give it both logs.

The index is made from the game: it stays in the game folder (texture_index.txt), is never committed, sent or put in a
report, and the next build makes it again when the RomFS changed (its first line's stamp)."""
import argparse
import concurrent.futures
import fnmatch
import hashlib
import os
import re
import struct
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:   # (python -I leaves the script folder off)
    sys.path.insert(0, HERE)

INDEX = "texture_index.txt"
FORMAT = 1   # (the file's format: host/texture_packs.c reads this number in the first line and takes no other)
HEADER = "# longshot texture index %d %s\n"
NOTE = "# made from this game folder's own RomFS by nx2/texture_index.py: it stays on this PC, never share it\n"
COLUMNS = "# file\tname\tformat\twidth\theight\tlevels\tkind\toffset\tsize\tsignature\n"
M = (1 << 64) - 1
CHUNK = 64 << 20   # (astc_reuse::Hasher's pieces, as reuse_upload adds them: vk_texture.cpp)


# ---- the hashes, as the renderer computes them ----

P1, P2, P3, P4, P5 = (0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5)


def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & M


def _round(acc, v):
    return (_rotl((acc + v * P2) & M, 31) * P1) & M


def _merge(acc, v):
    return ((acc ^ _round(0, v)) * P1 + P4) & M


def xxh64(data, seed=0):
    """XXH64 of bytes (gpu/vk/astc_reuse.h xxh64; Yann Collet's, BSD-2). Plain Python: tens of MB a second"""
    data = memoryview(data).cast("B")
    n = len(data)
    p = 0
    if n >= 32:
        v1, v2, v3, v4 = (seed + P1 + P2) & M, (seed + P2) & M, seed & M, (seed - P1) & M
        words = struct.unpack_from("<%dQ" % (n // 32 * 4), data, 0)
        for i in range(0, len(words), 4):
            v1 = _round(v1, words[i])
            v2 = _round(v2, words[i + 1])
            v3 = _round(v3, words[i + 2])
            v4 = _round(v4, words[i + 3])
        p = n // 32 * 32
        h = (_rotl(v1, 1) + _rotl(v2, 7) + _rotl(v3, 12) + _rotl(v4, 18)) & M
        h = _merge(_merge(_merge(_merge(h, v1), v2), v3), v4)
    else:
        h = (seed + P5) & M
    h = (h + n) & M
    while p + 8 <= n:
        h = (_rotl(h ^ _round(0, struct.unpack_from("<Q", data, p)[0]), 27) * P1 + P4) & M
        p += 8
    if p + 4 <= n:
        h = (_rotl(h ^ (struct.unpack_from("<I", data, p)[0] * P1 & M), 23) * P2 + P3) & M
        p += 4
    while p < n:
        h = (_rotl(h ^ (data[p] * P5 & M), 11) * P1) & M
        p += 1
    h ^= h >> 33
    h = h * P2 & M
    h ^= h >> 29
    h = h * P3 & M
    h ^= h >> 32
    return h


def full_hash(data):
    """The renderer's hash of a texture's storage: astc_reuse::Hasher over it in 64 MB pieces (each seeded with the hash so
    far XOR the piece's length), with the low bit set as Texture::blocks_hash keeps it (0 means none there)"""
    data = memoryview(data).cast("B")
    h = 0
    for at in range(0, len(data), CHUNK):
        piece = data[at:at + CHUNK]
        h = xxh64(piece, h ^ len(piece))
    return h | 1


def signature(size, data):
    """gpu/vk/texture_ahead.h signature(0, 0, 0, 0, 0, size, data): eight runs of 64 bytes spread over `size` bytes of data"""
    h = 1469598103934665603
    for v in (0, 0, 0, 0, 0, size):
        h = ((h ^ v) * 1099511628211) & M
    if size >= 64:
        step = (size - 64) // 7
        for k in range(8):
            for w in struct.unpack_from("<8Q", data, step * k):
                h = ((h ^ w) * 1099511628211) & M
    return h or 1


# ---- the BNTX files ----

def brti_entries(b):
    """[(name, format, width, height, levels, kind, data offset, size)] of a Switch 2 BNTX's textures (as nx2/prompt_assets.py's
    bntx_textures reads them, with the image size at BRTI + 0x50). kind: "2d" for one 2D layer, else "array", "3d", "cube" or
    "other" (only "2d" can be replaced). Entries whose fields do not fit the file are left out; a file that is not a BNTX: []"""
    n = len(b)
    if n < 0x30 or b[:4] != b"BNTX":
        return []
    count, = struct.unpack_from("<I", b, 0x24)
    info, = struct.unpack_from("<Q", b, 0x28)
    out = []
    for i in range(min(count, 4096)):
        if info + 8 * i + 8 > n:
            break
        p, = struct.unpack_from("<Q", b, info + 8 * i)
        if p + 0x78 > n or b[p:p + 4] != b"BRTI":
            continue
        levels, = struct.unpack_from("<H", b, p + 0x16)
        fmt, = struct.unpack_from("<I", b, p + 0x1C)
        w, h, depth, layers = struct.unpack_from("<IIII", b, p + 0x24)
        size, = struct.unpack_from("<I", b, p + 0x50)
        view = b[p + 0x5C]
        no, mips = struct.unpack_from("<Q", b, p + 0x60)[0], struct.unpack_from("<Q", b, p + 0x70)[0]
        if no + 2 > n or mips + 8 > n:
            continue
        nl, = struct.unpack_from("<H", b, no)
        if no + 2 + nl > n:
            continue
        try:
            name = bytes(b[no + 2:no + 2 + nl]).decode("utf-8")
        except UnicodeDecodeError:
            continue
        if not name or any(c < " " or c in "/\\" for c in name):
            continue
        data, = struct.unpack_from("<Q", b, mips)
        if not size or data + size > n:
            continue
        kind = "2d" if view == 1 and depth <= 1 and layers <= 1 else \
            "array" if view in (4, 5) else "3d" if view == 2 else "cube" if view in (3, 8) else "other"
        out.append((name, fmt, w, h, levels, kind, data, size))
    return out


def index_lines(rel, b):
    """The index's lines for one decompressed .bntx.zs file (rel: its RomFS path, '/' between folders)"""
    lines = []
    for name, fmt, w, h, levels, kind, data, size in brti_entries(b):
        sig = signature(size, memoryview(b)[data:data + size])
        lines.append("%s\t%s\t%x\t%d\t%d\t%d\t%s\t%d\t%d\t%016x\n" % (rel, name, fmt, w, h, levels, kind, data, size, sig))
    return lines


def bntx_files(romfs):
    """Every **/*.bntx.zs under the RomFS: [(rel, path, size, mtime_ns)], sorted by rel"""
    found = []
    for top, dirs, files in os.walk(romfs):
        dirs.sort()
        for f in files:
            if f.lower().endswith(".bntx.zs"):
                path = os.path.join(top, f)
                st = os.stat(path)
                rel = os.path.relpath(path, romfs).replace(os.sep, "/")
                found.append((rel, path, st.st_size, st.st_mtime_ns))
    found.sort()
    return found


def stamp_of(files):
    """What the index is made from: the files' names, sizes and times, and this script's format"""
    h = hashlib.sha256(b"texture index %d\n" % FORMAT)
    for rel, _, size, mtime in files:
        h.update(("%s\t%d\t%d\n" % (rel, size, mtime)).encode("utf-8"))
    return h.hexdigest()[:32]


def index_stamp(path):
    try:
        with open(path, encoding="utf-8") as f:
            m = re.match(r"# longshot texture index (\d+) ([0-9a-f]+)$", f.readline().rstrip("\n"))
        return m and int(m[1]) == FORMAT and m[2]
    except OSError:
        return None


def build(romfs, out, incremental=True, jobs=None, read=None):
    """Writes <out>/texture_index.txt; returns the number of textures (None: left as it was, made from the same files).
    read(path): a file's decompressed bytes (the game's zs dictionary; tests give their own)"""
    files = bntx_files(romfs)
    stamp = stamp_of(files)
    path = os.path.join(out, INDEX)
    if incremental and index_stamp(path) == stamp:
        return None
    if read is None:
        import prompt_assets
        dictionary = prompt_assets.zs_dictionary(romfs)
        local = threading.local()

        def read(p):
            import zstandard
            if not hasattr(local, "d"):   # (a decompressor is not shared between threads)
                local.d = zstandard.ZstdDecompressor(dict_data=zstandard.ZstdCompressionDict(dictionary))
            with open(p, "rb") as f:
                data = f.read()
            if zstandard.frame_content_size(data) > 0:
                return local.d.decompress(data)
            return local.d.stream_reader(data).read()

    def one(entry):
        rel, p = entry[0], entry[1]
        try:
            return index_lines(rel, read(p))
        except Exception as e:   # (one unreadable file is left out, and said; the others are indexed)
            print("texture index: %s left out: %s" % (rel, e), file=sys.stderr, flush=True)
            return []

    # (threads: zstandard lets go of the GIL while it decompresses, which is most of the time)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs or min(16, os.cpu_count() or 4)) as pool:
        parts = list(pool.map(one, files))
    tmp = path + ".new"
    n = 0
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(HEADER % (FORMAT, stamp))
        f.write(NOTE)
        f.write(COLUMNS)
        for lines in parts:
            f.writelines(lines)
            n += len(lines)
    os.replace(tmp, path)
    return n


# ---- reading it back ----

class Entry:
    __slots__ = ("file", "name", "format", "width", "height", "levels", "kind", "offset", "size", "signature")

    def __init__(self, cols):
        self.file, self.name = cols[0], cols[1]
        self.format, self.width, self.height, self.levels = int(cols[2], 16), int(cols[3]), int(cols[4]), int(cols[5])
        self.kind, self.offset, self.size, self.signature = cols[6], int(cols[7]), int(cols[8]), int(cols[9], 16)

    def path_form(self):
        """textures/<the file's RomFS path without .bntx.zs>/<name>.png: always one texture"""
        return "textures/%s/%s.png" % (self.file[:-len(".bntx.zs")], self.name)


def read_index(folder):
    path = folder if folder.endswith(INDEX) else os.path.join(folder, INDEX)
    entries = []
    with open(path, encoding="utf-8") as f:
        first = f.readline()
        if not re.match(r"# longshot texture index %d " % FORMAT, first):
            raise SystemExit("%s: not a texture index this Longshot reads (build the game again)" % path)
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            cols = line.rstrip("\n").split("\t")
            if len(cols) == 10:
                entries.append(Entry(cols))
    return entries


def list_names(folder, match=None, every=False, out=sys.stdout):
    """What a pack's author names: each replaceable texture (2D, one layer) with the file name to give its image"""
    entries = read_index(folder)
    names = {}   # (by name in any case, as host/texture_packs.c matches them)
    for e in entries:
        names[e.name.lower()] = names.get(e.name.lower(), 0) + 1
    shown = 0
    for e in entries:
        if e.kind != "2d" and not every:
            continue
        if match and not (fnmatch.fnmatchcase(e.name.lower(), match.lower()) or match.lower() in e.path_form().lower()):
            continue
        n = names[e.name.lower()]
        short = "textures/%s.png" % e.name if n == 1 else "(the name is in %d files: use the long form)" % n
        out.write("%-60s %-80s %5dx%-5d format %04x%s\n" % (short, e.path_form(), e.width, e.height, e.format,
                                                           "" if e.kind == "2d" else "  (%s: not replaceable)" % e.kind))
        shown += 1
    out.write("%d of %d textures\n" % (shown, len(entries)))
    return shown


# ---- spike S5's check ----

LOG_LINE = re.compile(r"vk: texture hash #\d+ gpu (0x[0-9a-f]+|0) NVN (0x[0-9a-f]+|0) (\d+)x(\d+) levels (\d+)( ASTC)? size (\d+) "
                      r"xxh64 ([0-9a-f]{16}) sig ([0-9a-f]{16})")


def check_logs(logs, folder, romfs, out=sys.stdout, read=None):
    """RX_VK_LOG_TEX_HASH's lines (gpu/vk/vk_texture.cpp: one per first whole upload, its L.size, full hash and signature) against
    the index: how many uploads the index knows by signature, and whether the full hash of the file's data equals the
    upload's (S5's assumption). With two logs of one area, also how many hashes both runs have (stable between runs).
    Returns (known by signature, same hash, different hash)"""
    entries = read_index(folder)
    by_sig = {}
    for e in entries:
        by_sig.setdefault((e.size, e.signature), []).append(e)
    if read is None:
        import prompt_assets
        dictionary = prompt_assets.zs_dictionary(romfs)

        def read(p):
            return prompt_assets.read_zs(romfs, p, dictionary)
    runs = []
    for log in logs:
        seen = {}
        with open(log, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = LOG_LINE.search(line)
                if m:
                    seen[(int(m[7]), int(m[9], 16))] = (int(m[8], 16), bool(m[6]), int(m[2], 16))
        runs.append(seen)
    known = same = differ = 0
    files = {}
    for (size, sig), (h, astc, nvn) in sorted(runs[0].items()):
        cands = by_sig.get((size, sig))
        if not cands:
            continue
        known += 1
        e = cands[0]
        if e.file not in files:
            files.clear()   # (one file kept at a time: some are hundreds of MB)
            files[e.file] = read(e.file)
        b = files[e.file]
        mine = full_hash(memoryview(b)[e.offset:e.offset + e.size])
        if mine == h:
            same += 1
        else:
            differ += 1
            out.write("different: %s %s (NVN %#x%s, %d bytes): upload %016x, file %016x\n" % (e.file, e.name, nvn,
                                                                                         " ASTC" if astc else "", size, h, mine))
    out.write("%d uploads logged, %d known by signature, %d with the file's hash, %d with another\n" % (
        len(runs[0]), known, same, differ))
    sizes = {e.size for e in entries}
    near = sum(1 for (size, _) in runs[0] if size not in sizes and any(size - s <= (256 << 10) and s < size for s in sizes))
    out.write("%d uploads have a size no index entry has (%d of them up to 256 KB past one: padding?)\n" % (
        sum(1 for (size, _) in runs[0] if size not in sizes), near))
    if len(runs) > 1:
        a = {h for h, _, _ in runs[0].values()}
        b = {h for h, _, _ in runs[1].values()}
        out.write("both runs: %d hashes in common of %d and %d\n" % (len(a & b), len(a), len(b)))
    return known, same, differ


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--romfs", help="the game's RomFS folder")
    p.add_argument("--out", help="the game folder: texture_index.txt is written there")
    p.add_argument("--full", action="store_true", help="made again even when the RomFS has not changed")
    p.add_argument("--jobs", type=int)
    p.add_argument("--list", metavar="GAME", help="list the textures a pack can replace, from GAME's texture_index.txt")
    p.add_argument("--match", help="with --list: names matching this (a glob like *_Alb, or a part of the path)")
    p.add_argument("--all", action="store_true", help="with --list: the textures that cannot be replaced too")
    p.add_argument("--check-log", nargs="+", metavar="LOG", help="spike S5's check: RX_VK_LOG_TEX_HASH logs against the index")
    p.add_argument("--index", metavar="GAME", help="with --check-log: the game folder holding texture_index.txt")
    a = p.parse_args()
    if a.list:
        list_names(a.list, a.match, a.all)
        return 0
    if a.check_log:
        if not a.index or not a.romfs:
            p.error("--check-log needs --index and --romfs")
        check_logs(a.check_log, a.index, a.romfs)
        return 0
    if not a.romfs or not a.out:
        p.error("--romfs and --out are needed")
    n = build(a.romfs, a.out, incremental=not a.full, jobs=a.jobs)
    print("texture index: %s" % ("unchanged" if n is None else "%d textures" % n), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
