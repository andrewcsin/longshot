"""Game-free: the members of the packs mods serve get size table entries that fit (host/restbl.c restbl_pack_raise, host/mods.c
pack_members). The game loads each member of an actor pack (Pack/Actor/x.pack.zs, a SARC archive) as a resource of its own, in
a heap sized by the member's own entry, and those entries fit to the byte. A mod that grows a member and ships no size table,
or a stale one, used to keep the game's entry: the member loads, the heap runs out for what is parsed out of it, and the game
waits at a loading screen for ever. On made-up archives and tables, no game data:

- restbl_pack_raise alone: a member that grew is raised as restbl_grow says, one as large or smaller is not, one the game's
  table does not list (streamed) is not, a .zs member is sized by its frame, a member new to the pack gets an estimate, a pack
  the game lacks has every member estimated, a second pass raises nothing, a pack or a game copy that is not a SARC archive
  gives -1, and a table that already holds a larger entry keeps it;
- the shape that crashed the game with growth in proportion: a BYML parameter file that grows to several times its size by
  list elements (made-up sizes of that shape) gets at least 8 entry bytes a byte grown plus 4 KiB, well above what the
  proportion gives; an .ainb member that grows keeps the proportion;
- host/mods.c as it is (Windows' own file calls on Windows, host/posix's on Linux), over a game folder whose packs are
  compressed with a dictionary of Pack/ZsDic.pack.zs as the game's are (made up and trained here; needs the zstandard
  package, else that half is skipped): the merged table served for the game's has the grown members' entries, two mods
  growing one pack are served one pack of both copies (host/mods.c merge_archives, tests/test_mods_archives.py) and its
  members' entries are raised: the lower mod's member where both grew it, the other mod's where only that one did; a pack
  that cannot be read is named in the log, and the log line counts the members and packs.

python -I -B tests/test_mods_packs.py [--cc gcc]
"""
import argparse
import os
import random
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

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
PLAIN_PACK = "Pack/Actor/Made_Up_B.pack.zs"
BAD_PACK = "Pack/Actor/Made_Up_C.pack.zs"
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
        raise SystemExit("test_mods_packs: FAIL: " + what)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def sarc(files):
    """a SARC archive of {name: bytes}, as the game's tools write one (nodes sorted by their names' hash)"""
    def name_hash(name):
        h = 0
        for c in name.encode():
            h = (h * 0x65 + c) & 0xFFFFFFFF
        return h
    names = sorted(files, key=name_hash)
    sfnt, offs = b"", {}
    for n in names:
        offs[n] = len(sfnt)
        sfnt += n.encode() + b"\0"
        sfnt += b"\0" * (-len(sfnt) % 4)
    nodes_size = 0x0C + 16 * len(names)
    data_at = 0x14 + nodes_size + 8 + len(sfnt)
    data_at += -data_at % 0x80
    data, nodes = b"", b""
    for n in names:
        data += b"\0" * (-len(data) % 8)
        nodes += struct.pack("<IIII", name_hash(n), 0x01000000 | offs[n] // 4, len(data), len(data) + len(files[n]))
        data += files[n]
    head_rest = b"SFAT" + struct.pack("<HHI", 0x0C, len(names), 0x65) + nodes + b"SFNT" + struct.pack("<HH", 8, 0) + sfnt
    body = head_rest + b"\0" * (data_at - 0x14 - len(head_rest)) + data
    return b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, 0x14 + len(body), data_at, 0x100, 0) + body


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


def unframe(data):
    size, = struct.unpack_from("<I", data, 6)
    out, at = b"", 10
    while True:
        bh = int.from_bytes(data[at:at + 3], "little")
        out += data[at + 3:at + 3 + (bh >> 3)]
        at += 3 + (bh >> 3)
        if bh & 1:
            check(len(out) == size, "the merged table's frame")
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


# ---- the rules' version: a size table made from the final files is kept by host/restbl.h RESTBL_RULES (host/mods.c
# fit_sizes), so a change to the rules that size a file must bump it, or a table made by the old rules is served. Each
# number's rules, by their text's SHA-256: a change to them fails here until RESTBL_RULES is bumped and its hash added
RULES = {1: "a223d9929af912b3615d877eb2bfa6629de755be59f3b2902171eb018098dcc7"}


def rules_check():
    import hashlib
    import re
    from srccut import block
    text = (ROOT / "host/restbl.c").read_text(encoding="utf-8")
    parts = [block(text, m) for m in ("static unsigned type_factor(", "uint32_t restbl_estimate(", "uint32_t restbl_grow(",
                                      "int restbl_pack_raise(", "static uint64_t frame_content_size(")]
    parts += [line for line in text.splitlines() if line.startswith(("#define RESTBL_BYML_GROWTH", "#define RESTBL_BYML_SLACK"))]
    digest = hashlib.sha256("\n".join(parts).encode()).hexdigest()
    rules = re.search(r"^#define RESTBL_RULES (\d+)$", (ROOT / "host/restbl.h").read_text(encoding="utf-8"), re.M)
    check(rules is not None and int(rules.group(1)) == max(RULES), "host/restbl.h RESTBL_RULES is not the last of RULES here")
    check(RULES[max(RULES)] == digest, "host/restbl.c's sizing rules changed (%s): bump RESTBL_RULES in host/restbl.h and add "
          "{%d: \"%s\"} to RULES here, so tables made by the old rules are made again" % (digest, max(RULES) + 1, digest))
    print("ok: the sizing rules are RESTBL_RULES %d's" % max(RULES))


# ---- restbl_pack_raise alone
ALONE_MAIN = r'''#include <stdio.h>
#include <stdlib.h>
#include "restbl.h"
static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static void note(const char *key, uint32_t was, uint32_t now, void *ctx) { (void)ctx; printf("note %s %u %u\n", key, was, now); }
int main(int argc, char **argv) {   /* table base mod orig|- [shipped]: the raise, then the entries asked for */
    if (argc < 5) return 2;
    size_t tn, bn, mn, on = 0, sn;
    uint8_t *tb = load(argv[1], &tn), *bb = load(argv[2], &bn), *mb = load(argv[3], &mn), *ob = argv[4][0] == '-' ? NULL : load(argv[4], &on);
    Restbl *base = restbl_parse(bb, bn), *t = restbl_parse(tb, tn);
    if (!base || !t) return 3;
    printf("raised %d\n", restbl_pack_raise(t, base, mb, mn, ob, on, note, NULL));
    printf("again %d\n", restbl_pack_raise(t, base, mb, mn, ob, on, NULL, NULL));
    for (int i = 5; i < argc; i++) {
        uint32_t v = 0;
        printf("entry %s %u\n", argv[i], restbl_get(t, argv[i], &v) ? v : 0);
    }
    (void)sn;
    return 0;
}
'''

BASE = {D + "Grown.bgyml": 5352, D + "Same.bgyml": 5400, D + "Shrunk.bgyml": 5500, D + "Packed.bgyml": 5600,
        D + "Bigger.bgyml": 6000, D + "Lists.bgyml": 34000, D + "Logic.ainb": 20400}
ORIG = {D + "Grown.bgyml": bytes(152), D + "Same.bgyml": bytes(50), D + "Shrunk.bgyml": bytes(200),
        D + "Streamed.bgyml": bytes(10), D + "Packed.bgyml.zs": raw_frame(bytes(100)), D + "Bigger.bgyml": bytes(100),
        D + "Lists.bgyml": bytes(15000), D + "Logic.ainb": bytes(20000)}
MOD = {D + "Grown.bgyml": bytes(304), D + "Same.bgyml": bytes(50), D + "Shrunk.bgyml": bytes(100),
       D + "Streamed.bgyml": bytes(4000), D + "Packed.bgyml.zs": raw_frame(bytes(400)), D + "Bigger.bgyml": bytes(110),
       D + "New.bgyml": bytes(100), D + "Lists.bgyml": bytes(56000), D + "Logic.ainb": bytes(30000)}


def alone_checks(cc, tmp):
    (tmp / "alone.c").write_text(ALONE_MAIN, encoding="utf-8")
    exe = tmp / ("alone.exe" if WINDOWS else "alone")
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "alone.c"),
                    str(ROOT / "host/restbl.c"), "-o", str(exe)], check=True)

    def run(table, mod, orig, *keys):
        (tmp / "t").write_bytes(restbl(table))
        (tmp / "b").write_bytes(restbl(BASE))
        (tmp / "m").write_bytes(mod)
        if orig is not None:
            (tmp / "o").write_bytes(orig)
        out = subprocess.run([str(exe), str(tmp / "t"), str(tmp / "b"), str(tmp / "m"), str(tmp / "o") if orig is not None else "-",
                              *keys], capture_output=True, text=True, timeout=60)
        check(out.returncode == 0, "the restbl_pack_raise harness failed (exit %d)\n%s" % (out.returncode, out.stderr))
        res = {"notes": {}, "entries": {}}
        for line in out.stdout.splitlines():
            w = line.split()
            if w[0] in ("raised", "again"):
                res[w[0]] = int(w[1])
            elif w[0] == "note":
                res["notes"][w[1]] = (int(w[2]), int(w[3]))
            elif w[0] == "entry":
                res["entries"][w[1]] = int(w[2])
        return res

    keys = [D + n for n in ("Grown.bgyml", "Same.bgyml", "Shrunk.bgyml", "Streamed.bgyml", "Packed.bgyml", "Bigger.bgyml",
                            "New.bgyml", "Lists.bgyml", "Logic.ainb")]
    # (the table already holds a larger entry for Bigger than its growth asks: kept)
    table = dict(BASE, **{D + "Bigger.bgyml": 20000})
    r = run(table, sarc(MOD), sarc(ORIG), *keys)
    want = {D + "Grown.bgyml": grow(5352, 152, 304), D + "Same.bgyml": 5400, D + "Shrunk.bgyml": 5500, D + "Streamed.bgyml": 0,
            D + "Packed.bgyml": grow(5600, 100, 400), D + "Bigger.bgyml": 20000, D + "New.bgyml": estimate_bgyml(100),
            D + "Lists.bgyml": grow(34000, 15000, 56000), D + "Logic.ainb": grow(20400, 20000, 30000, byml=False)}
    check(r["entries"] == want, "one pack against the game's copy: %s, not %s" % (r["entries"], want))
    # (the shape that crashed in the game with growth in proportion: 34,000 * 56,000 / 15,000 = 126,934; the BYML rule)
    lists = r["entries"][D + "Lists.bgyml"]
    check(lists >= 34000 + 8 * 41000 + 4096 and lists > 2 * ((34000 * 56000 + 14999) // 15000),
          "a BYML member grown by list elements: %d" % lists)
    check(r["entries"][D + "Logic.ainb"] == (20400 * 30000 + 19999) // 20000 + 31 & ~31,
          "an .ainb member keeps the proportion: %d" % r["entries"][D + "Logic.ainb"])
    check(r["raised"] == 5 and r["again"] == 0, "raised %s, then %s (5, then 0)" % (r.get("raised"), r.get("again")))
    check(set(r["notes"]) == {D + "Grown.bgyml", D + "Packed.bgyml", D + "New.bgyml", D + "Lists.bgyml", D + "Logic.ainb"}
          and r["notes"][D + "Grown.bgyml"] == (5352, want[D + "Grown.bgyml"]) and r["notes"][D + "New.bgyml"][0] == 0,
          "the notes: %s" % r["notes"])
    # (a pack the game lacks: each member an estimate, never below an entry the table has)
    r = run(BASE, sarc({D + "Grown.bgyml": bytes(304), D + "New.bgyml": bytes(100)}), None, D + "Grown.bgyml", D + "New.bgyml")
    check(r["entries"] == {D + "Grown.bgyml": max(5352, estimate_bgyml(304)), D + "New.bgyml": estimate_bgyml(100)},
          "a pack the game lacks: %s" % r["entries"])
    for what, mod, orig in (("a mod pack that is not a SARC archive", b"SARX" + bytes(64), sarc(ORIG)),
                            ("a game copy that is not a SARC archive", sarc(MOD), bytes(64)),
                            ("a member outside the archive", sarc(MOD)[:-40], sarc(ORIG))):
        r = run(BASE, mod, orig, D + "Grown.bgyml")
        check(r["raised"] == -1 and r["entries"][D + "Grown.bgyml"] == 5352, "%s: %s" % (what, r))
    print("ok: restbl_pack_raise: grown, same, smaller, streamed, .zs and new members; a BYML member grown by lists past the "
          "proportion; an .ainb member in proportion; a new pack; a larger entry kept; 3 unreadable packs refused")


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
int main(int argc, char **argv) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    for (int i = 1; i < argc; i++) {
        char out[4096] = "";
        const int r = hos_romfs_resolve(argv[i], out, sizeof out);
        printf("open %s: %s\n", argv[i], r ? out : "(the game's)");
    }
    return 0;
}
'''
HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n")


def build_mods(cc, tmp, exe):
    src = tmp / "src"
    src.mkdir()
    for f in ("mods.c", "zs.c"):
        (src / f).write_bytes((ROOT / "host" / f).read_bytes())
    (src / "hos.h").write_text(HOS_H, encoding="utf-8")
    (tmp / "main.c").write_text(MODS_MAIN, encoding="utf-8")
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
    subprocess.run([cc] + flags + sources + [str(ZSTD / f) for f in ZSTD_SOURCES] + ["-o", str(exe)], check=True)


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def mods_checks(cc, tmp, zstandard):
    game = tmp / "game"
    exe = game / ("longshot.exe" if WINDOWS else "longshot")
    game.mkdir()
    build_mods(cc, tmp, exe)
    # a dictionary trained on made-up text, in Pack/ZsDic.pack.zs as the game keeps its own (a SARC in a frame without one)
    rnd = random.Random(7)
    words = [bytes(rnd.choice(b"abcdefghijklmnop") for _ in range(rnd.randint(3, 9))) for _ in range(60)]
    samples = [b" ".join(rnd.choice(words) for _ in range(rnd.randint(40, 200))) for _ in range(400)]
    zdict = zstandard.train_dictionary(4096, samples)
    check(zdict.dict_id() != 0, "the trained dictionary has no id")
    packer = zstandard.ZstdCompressor(level=3, dict_data=zdict)
    romfs = game / "romfs"
    put(romfs / "Pack/ZsDic.pack.zs", raw_frame(sarc({"zs.zsdic": zdict.as_bytes()})))
    text = lambda n: (b" ".join(words) * (n // 100 + 1))[:n]   # noqa: E731
    orig = {D + "Grown.bgyml": text(152), D + "Same.bgyml": text(50), D + "Two.bgyml": text(100)}
    put(romfs / PACK, packer.compress(sarc(orig)))
    put(romfs / PLAIN_PACK, raw_frame(sarc({D + "Plain.bgyml": text(100)})))
    put(romfs / BAD_PACK, raw_frame(sarc({D + "Bad.bgyml": text(100)})))
    put(romfs / TABLE, raw_frame(restbl({D + "Grown.bgyml": 5352, D + "Same.bgyml": 5400, D + "Two.bgyml": 5500,
                                         D + "Plain.bgyml": 5600, D + "Bad.bgyml": 5700, PACK[:-3]: 40000, PLAIN_PACK[:-3]: 20000,
                                         BAD_PACK[:-3]: 20000})))
    m = game / "mods"
    # 01 grows Grown and Two; 02 (lower) grows Grown more and leaves Two: one pack of both is served; 03 grows a member of a pack compressed
    # without a dictionary; 04 ships a pack whose frame names a dictionary the game does not have
    put(m / "01-first" / "romfs" / PACK, packer.compress(sarc(dict(orig, **{D + "Grown.bgyml": text(400),
                                                                          D + "Two.bgyml": text(900)}))))
    put(m / "02-second" / "romfs" / PACK, packer.compress(sarc(dict(orig, **{D + "Grown.bgyml": text(600)}))))
    put(m / "03-plain" / "romfs" / PLAIN_PACK, raw_frame(sarc({D + "Plain.bgyml": text(250)})))
    other = zstandard.train_dictionary(4096, samples[::-1], dict_id=0x5EED)
    put(m / "04-bad" / "romfs" / BAD_PACK, zstandard.ZstdCompressor(level=3, dict_data=other).compress(
        sarc({D + "Bad.bgyml": text(800)})))
    env = dict(os.environ, HOS_MODS=str(m), TEST_ROMFS=str(romfs), TEST_GAME_EXE=str(exe))
    r = subprocess.run([str(exe), TABLE], env=env, cwd=game, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, "the mods fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
    out = r.stdout
    served = next((line.split(": ", 1)[1] for line in out.splitlines() if line.startswith("open " + TABLE)), "")
    check("modcache" in served.replace("\\", "/"), "the merged table is not served:\n" + out)
    t = table_entries(unframe(Path(served).read_bytes()))
    e = lambda k: t.get(zlib.crc32(k.encode()), 0)   # noqa: E731
    check(e(D + "Grown.bgyml") == grow(5352, 152, 600), "Grown, the lower mod's where both grew it: %d" % e(D + "Grown.bgyml"))
    check(e(D + "Two.bgyml") == grow(5500, 100, 900), "Two, grown only in the mod above: served too, so raised: %d" % e(D + "Two.bgyml"))
    check(e(D + "Same.bgyml") == 5400, "Same: %d" % e(D + "Same.bgyml"))
    check(e(D + "Plain.bgyml") == grow(5600, 100, 250), "a pack without a dictionary: %d" % e(D + "Plain.bgyml"))
    check(e(D + "Bad.bgyml") == 5700, "the pack that cannot be read: %d" % e(D + "Bad.bgyml"))
    check("mods: %s (04-bad) cannot be read as a pack (the mod's copy cannot be decompressed): its members keep the game's "
          "entries" % BAD_PACK in out,
          "the unreadable pack is not named:\n" + out)
    check("3 for the members of 2 packs, served from modcache" in out and " of which packs " in out,
          "the log line's count and its parts of the time:\n" + out)
    check("mods: resource size table: %s in %s (merged): entry 5352 -> %d" % (D + "Grown.bgyml", PACK, grow(5352, 152, 600))
          in out, "the member's log line:\n" + out)
    print("ok: host/mods.c: members of dictionary-compressed and plain packs raised from the pack that is served, an "
          "unreadable pack named, the log's count")

    # the table is kept by what it was made of (modcache/rsizetable.txt, the files' content hashes in modcache/hashes.txt): a
    # second start with the same files serves it as it is, writes nothing and reads no file whole again
    cache = game / "modcache"
    stamps = {f.name: f.stat().st_mtime_ns for f in (cache / "rsizetable.zs", cache / "rsizetable.txt", cache / "hashes.txt")}
    table_bytes = Path(served).read_bytes()
    r = subprocess.run([str(exe), TABLE], env=env, cwd=game, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, "the second start failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
    again = next((line.split(": ", 1)[1] for line in r.stdout.splitlines() if line.startswith("open " + TABLE)), "")
    check(again == served and Path(again).read_bytes() == table_bytes and
          "mods: resource size table: as made before from the same files" in r.stdout and "for the members of" in r.stdout,
          "a second start with the same files does not serve the table made before:\n" + r.stdout)
    check({f: (cache / f).stat().st_mtime_ns for f in stamps} == stamps, "a second start with the same files wrote modcache again")
    # one mod's pack changed (a member grown more): made again, with the new member's entry
    put(m / "03-plain" / "romfs" / PLAIN_PACK, raw_frame(sarc({D + "Plain.bgyml": text(500)})))
    r = subprocess.run([str(exe), TABLE], env=env, cwd=game, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0 and "as made before" not in r.stdout.split("resource size table:", 1)[-1].split("\n", 1)[0],
          "a changed pack: the table is not made again:\n" + r.stdout)
    t = table_entries(unframe(Path(served).read_bytes()))
    check(t.get(zlib.crc32((D + "Plain.bgyml").encode()), 0) == grow(5600, 100, 500), "a changed pack: its member's entry")
    # another order: the table is made again (another copy of the pack is served)
    (game / "mods.json").write_text('{"mods": [{"id": "local/02-second", "enabled": true}, {"id": "local/01-first", "enabled": true}]}',
                                    encoding="utf-8")
    r = subprocess.run([str(exe), TABLE], env=env, cwd=game, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0 and "mods: resource size table: as made before" not in r.stdout, "another order: the table made before is "
          "served:\n" + r.stdout)
    print("ok: host/mods.c: the table made before served as it is for the same files, made again for a changed file or order")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mods-packs-") as tmp:
        tmp = Path(tmp)
        rules_check()
        alone_checks(a.cc, tmp)
        if sys.platform == "darwin":
            print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
            return
        try:
            import zstandard
        except ImportError:
            print("SKIP: host/mods.c over folders needs the zstandard package (a dictionary like the game's)")
            return
        (tmp / "mods").mkdir()
        mods_checks(a.cc, tmp / "mods", zstandard)
    print("PASS: the members of the packs mods serve")


if __name__ == "__main__":
    main()
