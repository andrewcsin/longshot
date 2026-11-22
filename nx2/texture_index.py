"""(longshot) The texture index: which of the game's textures is which, made from the player's own RomFS, so a texture pack can
name the game's textures and the renderer can know them when they are uploaded (the Modding API spec's 6.3,
assets/modding/docs/textures.md, docs/dev/reference/architecture.md#texture-packs-replace-at-upload).

    python -I nx2/texture_index.py --list <game folder> [--romfs <romfs>] [--match <text>]   (a pack's author: the names)
    python -I nx2/texture_index.py --romfs <romfs> --out <game folder>                       (only the index)
    python -I nx2/texture_index.py --check-log <log> [<log>] --index <game folder> --romfs <romfs>   (spike S5's check)

A texture in the renderer has no name and no stable place: it is a GPU address and a descriptor, and the game moves its
textures (host/oot_tex_compact.h). What it does have is its bytes. Each texture of the game is a BRTI in a .bntx.zs file
(21,658 files, nearly all one texture each, under Tex/), and its data is the texture's storage as the game uploads it. The
index lists, for every BRTI of every **/*.bntx.zs, the file, the texture's name, its BNTX format, size and level count, its
kind, where its data starts in the decompressed file and how many bytes it is (the BRTI's image size). Each file's header
alone is read (its first 16 KB decompressed, more for an archive of many textures): the game's build does not make the index.
host/texture_packs.c makes the same file at the first start with a texture pack on (and again when a RomFS folder's time
changed), and --list makes it when there is none. host/texture_packs.c then takes, for the textures a pack replaces only,
their data's signature and full XXH64 (gpu/vk/texture_pack.h) from the file the game is served. xxh64(), full_hash() and
signature() here are the same numbers, for the checks and --check-log.

UNVERIFIED (spike S5's key assumption): that a BRTI's data, image-size bytes from its data offset, is exactly the storage the
game uploads, L.size bytes from the texture's GPU address (host/nvn_layout.c), tail and level padding included. host/
nvn_layout.c's level sizes add up to the BRTI's image size for the files looked at by hand, but no game run has compared
the bytes. --check-log settles it: run the game twice with RX_VK_LOG_TEX_HASH=1 in one area, and give it both runs'
logs/longshot_texture_hashes.txt (the hashes go there, never to the log a crash report carries).

The index is made from the game: it stays in the game folder (modcache/texture_index.txt), is never committed, sent or put
in a report."""
import argparse
import concurrent.futures
import fnmatch
import os
import re
import struct
import sys
import threading
HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:   # (python -I leaves the script folder off)
    sys.path.insert(0, HERE)

INDEX = "texture_index.txt"
FORMAT = 2   # (the file's format: host/texture_packs.c takes no other)
HEADER = "# longshot texture index %d\n" % FORMAT
NOTE = "# made from this game folder's own RomFS by nx2/texture_index.py: it stays on this PC, never share it\n"
COLUMNS = "# file\tname\tformat\twidth\theight\tlevels\tkind\toffset\tsize\n"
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

def brti_entries(b, total=None):
    """[(name, format, width, height, levels, kind, data offset, size)] of a Switch 2 BNTX's textures. b: the file's first
    bytes, total: its whole size (None: b is the whole file). kind: "2d" for one 2D layer, else "array", "3d", "cube" or
    "other" (only "2d" can be replaced). Entries whose fields do not fit the file are left out; a file that is not a BNTX: [].
    Raises NeedMore when a header field lies past b but within the file (host/texture_packs.c's bntx_each reads alike)"""
    n = len(b)
    total = n if total is None else total
    if n < 0x30:
        if total > n:
            raise NeedMore()
        return []
    if b[:4] != b"BNTX":
        return []
    count, = struct.unpack_from("<I", b, 0x24)
    info, = struct.unpack_from("<Q", b, 0x28)

    def need(at, k):   # (True: there; False: past the file; NeedMore: past what was read)
        if at <= n and n - at >= k:
            return True
        if at <= total and total - at >= k:
            raise NeedMore()
        return False
    out = []
    for i in range(min(count, 4096)):
        ptr = info + 8 * i
        if ptr > total or total - ptr < 8:
            break
        if not need(ptr, 8):
            continue
        p, = struct.unpack_from("<Q", b, ptr)
        if not need(p, 0x78) or b[p:p + 4] != b"BRTI":
            continue
        no, = struct.unpack_from("<Q", b, p + 0x60)
        mips, = struct.unpack_from("<Q", b, p + 0x70)
        if not need(no, 2):
            continue
        nl, = struct.unpack_from("<H", b, no)
        if not need(no + 2, nl) or not need(mips, 8):
            continue
        levels, = struct.unpack_from("<H", b, p + 0x16)
        fmt, = struct.unpack_from("<I", b, p + 0x1C)
        w, h, depth, layers = struct.unpack_from("<IIII", b, p + 0x24)
        size, = struct.unpack_from("<I", b, p + 0x50)
        view = b[p + 0x5C]
        data, = struct.unpack_from("<Q", b, mips)
        if not size or not nl or data > total or size > total - data:
            continue
        try:
            name = bytes(b[no + 2:no + 2 + nl]).decode("utf-8")
        except UnicodeDecodeError:
            continue
        if any(c < " " or c in "/\\" for c in name):
            continue
        kind = "2d" if view == 1 and depth <= 1 and layers <= 1 else \
            "array" if view in (4, 5) else "3d" if view == 2 else "cube" if view in (3, 8) else "other"
        out.append((name, fmt, w, h, levels, kind, data, size))
    return out


class NeedMore(Exception):
    """A header field lies past the bytes read"""


def index_lines(rel, b, total=None):
    """The index's lines for one .bntx.zs file (rel: its RomFS path, '/' between folders; b: its first bytes, total its size)"""
    return ["%s\t%s\t%x\t%d\t%d\t%d\t%s\t%d\t%d\n" % (rel, name, fmt, w, h, levels, kind, data, size)
            for name, fmt, w, h, levels, kind, data, size in brti_entries(b, total)]


def bntx_files(romfs):
    """Every **/*.bntx.zs under the RomFS, sorted by rel, and the folders holding one with the RomFS's own (rel "")"""
    found, dirs = [], {""}
    for top, subdirs, files in os.walk(romfs):
        subdirs.sort()
        for f in files:
            if f.lower().endswith(".bntx.zs"):
                rel = os.path.relpath(os.path.join(top, f), romfs).replace(os.sep, "/")
                found.append(rel)
                dirs.add(rel.rsplit("/", 1)[0] if "/" in rel else "")
    return sorted(found), sorted(dirs)


def mtime_of(path):
    try:
        return int(os.stat(path).st_mtime)
    except OSError:
        return -1


def index_path(folder):
    return os.path.join(folder, "modcache", INDEX)


def index_current(romfs, path):
    """Whether the index at path is this format's and no folder it names changed since (host/texture_packs.c's rule)"""
    try:
        with open(path, encoding="utf-8") as f:
            if f.readline() != HEADER:
                return False
            dirs = 0
            for line in f:
                if not line.startswith("#"):
                    break
                if line.startswith("# dir\t"):
                    _, rel, mtime = line.rstrip("\n").split("\t")
                    if mtime_of(os.path.join(romfs, rel) if rel else romfs) != int(mtime):
                        return False
                    dirs += 1
            return dirs > 0
    except (OSError, ValueError):
        return False


def zs_prefix_reader(romfs):
    """read(path, want) -> (the first `want` bytes of a .zs file's content, its whole size), with the game's dictionary"""
    import prompt_assets
    import zstandard
    dictionary = zstandard.ZstdCompressionDict(prompt_assets.zs_dictionary(romfs))
    local = threading.local()

    def read(path, want):
        if not hasattr(local, "d"):   # (a decompressor is not shared between threads)
            local.d = zstandard.ZstdDecompressor(dict_data=dictionary)
        with open(path, "rb") as f:
            total = zstandard.frame_content_size(f.read(18))
            f.seek(0)
            with local.d.stream_reader(f) as r:
                data = r.read(want)
        return data, total if total > 0 else len(data)
    return read


def build(romfs, out, incremental=True, jobs=None, read=None):
    """Writes <out>/modcache/texture_index.txt; returns the number of textures (None: it was current). read(path, want):
    (a file's first `want` decompressed bytes, its whole size): the game's zs dictionary unless a test gives its own"""
    path = index_path(out)
    if incremental and index_current(romfs, path):
        return None
    files, dirs = bntx_files(romfs)
    read = read or zs_prefix_reader(romfs)

    def one(rel):
        want = 16384
        try:
            while True:   # (an archive of many textures has a longer header: more of it)
                b, total = read(os.path.join(romfs, rel), want)
                try:
                    return index_lines(rel, b, total)
                except NeedMore:
                    if len(b) < want or want >= 64 << 20:
                        return []
                    want *= 4
        except Exception as e:   # (one unreadable file is left out, and said; the others are indexed)
            print("texture index: %s left out: %s" % (rel, e), file=sys.stderr, flush=True)
            return []

    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs or min(16, os.cpu_count() or 4)) as pool:
        parts = list(pool.map(one, files))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".new"
    n = 0
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(HEADER)
        f.write(NOTE)
        for rel in dirs:
            f.write("# dir\t%s\t%d\n" % (rel, mtime_of(os.path.join(romfs, rel) if rel else romfs)))
        f.write(COLUMNS)
        for lines in parts:
            f.writelines(lines)
            n += len(lines)
    os.replace(tmp, path)
    return n


# ---- reading it back ----

class Entry:
    __slots__ = ("file", "name", "format", "width", "height", "levels", "kind", "offset", "size")

    def __init__(self, cols):
        self.file, self.name = cols[0], cols[1]
        self.format, self.width, self.height, self.levels = int(cols[2], 16), int(cols[3]), int(cols[4]), int(cols[5])
        self.kind, self.offset, self.size = cols[6], int(cols[7]), int(cols[8])

    def path_form(self):
        """textures/<the file's RomFS path without .bntx.zs>/<name>.png: always one texture"""
        return "textures/%s/%s.png" % (self.file[:-len(".bntx.zs")], self.name)


def read_index(folder):
    path = folder if folder.endswith(INDEX) else index_path(folder)
    entries = []
    with open(path, encoding="utf-8") as f:
        if f.readline() != HEADER:
            raise SystemExit("%s: not a texture index this Longshot reads (make it again: --list with --romfs)" % path)
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            cols = line.rstrip("\n").split("\t")
            if len(cols) == 9:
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

LOG_LINE = re.compile(r"vk: texture hash #\d+ gpu (0x[0-9a-f]+|0) NVN (0x[0-9a-f]+|0) (\d+)x(\d+) levels (\d+)( ASTC)? size (\d+)"
                      r"(?: of (\d+))? xxh64 ([0-9a-f]{16}) sig ([0-9a-f]{16})")
SLACK = 256 << 10   # (gpu/vk/texture_pack.h kSlack)


def check_logs(logs, folder, romfs, out=sys.stdout, read=None):
    """RX_VK_LOG_TEX_HASH's lines (gpu/vk/vk_texture.cpp: one per first whole upload, its L.size, full hash and signature;
    with a pack on, also over each replaced size up to kSlack below it, "size <n> of <L.size>") against the files: each index
    texture of a logged size has its data's signature taken, and a logged upload with that size and signature is known; its
    full hash must then be the file's (S5's assumption). With two logs of one area, also how many hashes both runs have.
    Returns (known by signature, same hash, different hash)"""
    entries = read_index(folder)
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
                    seen[(int(m[7]), int(m[10], 16))] = (int(m[9], 16), bool(m[6]), int(m[2], 16), m[8] is not None)
        runs.append(seen)
    sizes = {size for size, _ in runs[0]}
    by_sig = {}
    data = {}
    for e in sorted((e for e in entries if e.size in sizes), key=lambda e: e.file):
        if e.file not in data:
            data.clear()   # (one file kept at a time: some are hundreds of MB)
            data[e.file] = read(e.file)
        d = memoryview(data[e.file])[e.offset:e.offset + e.size]
        by_sig[(e.size, signature(e.size, d))] = (e, full_hash(d))
    known = same = differ = slack = 0
    for (size, sig), (h, astc, nvn, within) in sorted(runs[0].items()):
        if (size, sig) not in by_sig:
            continue
        known += 1
        e, mine = by_sig[(size, sig)]
        slack += within
        if mine == h:
            same += 1
        else:
            differ += 1
            out.write("different: %s %s (NVN %#x%s, %d bytes%s): upload %016x, file %016x\n" % (
                e.file, e.name, nvn, " ASTC" if astc else "", size, " of a longer storage" if within else "", h, mine))
    whole = {k for k, v in runs[0].items() if not v[3]}
    out.write("%d uploads logged, %d known by signature (%d of them over a size the slack reached), %d with the file's hash, "
              "%d with another\n" % (len(whole), known, slack, same, differ))
    index_sizes = {e.size for e in entries}
    near = sum(1 for (size, _) in whole if size not in index_sizes and any(0 < size - s <= SLACK for s in index_sizes))
    out.write("%d uploads have a size no index entry has (%d of them up to 256 KB past one: padding?)\n" % (
        sum(1 for (size, _) in whole if size not in index_sizes), near))
    if len(runs) > 1:
        a = {v[0] for v in runs[0].values()}
        b = {v[0] for v in runs[1].values()}
        out.write("both runs: %d hashes in common of %d and %d\n" % (len(a & b), len(a), len(b)))
    return known, same, differ


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--romfs", help="the game's RomFS folder")
    p.add_argument("--out", help="the game folder: modcache/texture_index.txt is written there")
    p.add_argument("--full", action="store_true", help="made again even when the RomFS has not changed")
    p.add_argument("--jobs", type=int)
    p.add_argument("--list", metavar="GAME", help="list the textures a pack can replace, from GAME's index (made first with --romfs)")
    p.add_argument("--match", help="with --list: names matching this (a glob like *_Alb, or a part of the path)")
    p.add_argument("--all", action="store_true", help="with --list: the textures that cannot be replaced too")
    p.add_argument("--check-log", nargs="+", metavar="LOG", help="spike S5's check: RX_VK_LOG_TEX_HASH's files (each run's "
                   "logs/longshot_texture_hashes.txt) against the files")
    p.add_argument("--index", metavar="GAME", help="with --check-log: the game folder holding modcache/texture_index.txt")
    a = p.parse_args()
    if a.list:
        romfs = a.romfs or os.path.join(a.list, "romfs")
        if os.path.isdir(romfs):
            n = build(romfs, a.list, incremental=not a.full, jobs=a.jobs)
            if n is not None:
                print("texture index: made, %d textures" % n, file=sys.stderr, flush=True)
        elif not os.path.isfile(index_path(a.list)):
            p.error("no index in %s and no RomFS to make it from: give --romfs" % a.list)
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
    print("texture index: %s" % ("current" if n is None else "%d textures" % n), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
