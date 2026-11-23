"""Game-free: a mod's resource size table and the button prompts' (host/prompts.c). The game reads one size table, and the
prompts' fonts are larger than the game's: before, a mod that shipped its own table won and the prompts switched their font
off (the Switch's icons in every text while a randomizer seed was loaded). Now the mod's table is served with the prompts'
entries merged into it. On made-up tables, no game data:

- merge_restbl, cut out of host/prompts.c: the mod's entries with the prompts' larger ones and those it lacks, hashed and
  named, sorted as the game's; tables it cannot merge refused (not a RESTBL, a wrong length, other name fields, out of order).

What the game is served for the size table, the font and a mod's file (and the documented file-mod example of
docs/dev/reference/mods.md) was checked here over game/mods.c's RomFS index; that index is the game side's Rust now
(content::layers, through longshot-game's hos_mods_romfs and hos_mods_file), with its own tests.

python -I -B tests/test_mods_size_table.py [--cc gcc]
"""
import argparse
import os
import re
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
TABLE = "System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs"
OTHER = "System/Resource/ResourceSizeTable.Product.110.Nin_Ounce_NVN2.rsizetable.zs"
FONT = "Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs"
GROWN = "Banc/Test/Test_Static.bcett.byml.zs"
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def restbl(hashed, named=(), name_size=160, magic=b"RESTBL"):
    """a size table as the game's: hashed (CRC, size) and named (path, size) entries, in the order given"""
    out = struct.pack("<6sIIII", magic, 1, name_size, len(hashed), len(named))
    out += b"".join(struct.pack("<II", c, s) for c, s in hashed)
    return out + b"".join(n.encode().ljust(name_size, b"\0") + struct.pack("<I", s) for n, s in named)


def merged(a, b):
    """the table host/prompts.c should make of a mod's (a) and ours (b), from their entries: each the larger, sorted"""
    def entries(t):
        ns, nh, nn = struct.unpack_from("<III", t, 10)
        hashed = dict(struct.unpack_from("<II", t, 22 + 8 * i) for i in range(nh))
        at = 22 + 8 * nh
        named = {t[at + (ns + 4) * i:at + (ns + 4) * i + ns].rstrip(b"\0").decode():
                 struct.unpack_from("<I", t, at + (ns + 4) * i + ns)[0] for i in range(nn)}
        return ns, hashed, named
    ns, ah, an = entries(a)
    _, bh, bn = entries(b)
    hashed = {k: max(ah.get(k, 0), bh.get(k, 0)) for k in set(ah) | set(bh)}
    named = {k: max(an.get(k, 0), bn.get(k, 0)) for k in set(an) | set(bn)}
    return restbl(sorted(hashed.items()), sorted(named.items(), key=lambda e: e[0].encode()), ns)


def frame(data):
    """data as a zstd frame of raw blocks of 128 KB, as host/prompts.c writes them (no zstandard needed)"""
    out = struct.pack("<IBBI", 0xFD2FB528, 0x80, 7 << 3, len(data))
    at = 0
    while True:
        k = min(len(data) - at, 131072)
        out += ((k << 3) | (at + k == len(data))).to_bytes(3, "little") + data[at:at + k]
        at += k
        if at == len(data):
            return out


def unframe(data):
    """the content of a frame of raw blocks (frame)"""
    check(data[:4] == b"\x28\xb5\x2f\xfd" and data[4] == 0x80, "the merged table is not a frame as write_zstd_raw writes")
    size, = struct.unpack_from("<I", data, 6)
    out, at = b"", 10
    while True:
        bh = int.from_bytes(data[at:at + 3], "little")
        check((bh >> 1) & 3 == 0, "a block that is not raw")
        out += data[at + 3:at + 3 + (bh >> 3)]
        at += 3 + (bh >> 3)
        if bh & 1:
            check(len(out) == size and at == len(data), "the frame's size or end")
            return out


# made-up tables: the game's (the font's entry: FONT_CRC, for the RomFS's font of GAME_FONT bytes); ours (the prompts': the
# game's with the font's entry raised to fit OUR_FONT, as host/prompts.c makes it at the start); two mods' (the first raises
# 0x10; the second a grown placement file's 0x20, a new file 0x50 and a named entry)
FONT_CRC = zlib.crc32(FONT[:-3].encode())   # (the table's key: the path without .zs)
OUR_FONT = struct.pack("<I", 0x18029A7F) + bytes(28)   # (prompts/External.bfotf, every face's: one font)
GAME_FONT = 16
NEED = len(OUR_FONT) + 300 - GAME_FONT   # (our font's size with the game's allowance over its own font)
GAME = [(0x10, 100), (0x20, 200), (0x40, 400), (FONT_CRC, 300)], [("Collide/A", 50), ("Collide/B", 60)]
OURS = restbl([(0x10, 100), (0x20, 200), (0x40, 400), (FONT_CRC, NEED)], GAME[1])
MOD_A = restbl([(0x10, 111), (0x20, 200), (0x40, 400), (FONT_CRC, 300)], GAME[1])
MOD_B = restbl([(0x10, 100), (0x20, 250), (0x40, 400), (0x50, 500), (FONT_CRC, 300)], [("Collide/A", 50), ("Collide/B", 70)])


def merge_checks(cc, src, tmp):
    harness = "\n".join([
        "#include <stdint.h>", "#include <stdio.h>", "#include <stdlib.h>", "#include <string.h>",
        re.search(r"static uint32_t rd32le\(.*", src).group(0),
        re.search(r"static void wr32le\(.*", src).group(0),
        block(src, "static int restbl_head("),
        block(src, "static int restbl_cmp("),
        block(src, "static long restbl_part("),
        block(src, "static uint8_t *merge_restbl("),
        "static uint8_t *load(const char *path, size_t *n) {",
        "    FILE *f = fopen(path, \"rb\");",
        "    static uint8_t buf[2][1 << 16];",
        "    static int k;",
        "    *n = fread(buf[k], 1, sizeof buf[k], f);",
        "    fclose(f);",
        "    return buf[k++];",
        "}",
        "int main(int argc, char **argv) {",
        "    if (argc != 4) return 2;",
        "    size_t an, bn, n;",
        "    int raised;",
        "    const uint8_t *a = load(argv[1], &an), *b = load(argv[2], &bn);",
        "    uint8_t *t = merge_restbl(a, an, b, bn, &n, &raised);",
        "    if (!t) { puts(\"refused\"); return 0; }",
        "    FILE *f = fopen(argv[3], \"wb\");",
        "    fwrite(t, 1, n, f);",
        "    fclose(f);",
        "    printf(\"%d\\n\", raised);",
        "    free(t);",
        "    return 0;",
        "}", ""])
    c, exe = tmp / "merge.c", tmp / ("merge.exe" if os.name == "nt" else "merge")
    c.write_text(harness, encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)

    def run(a, b):
        (tmp / "a").write_bytes(a)
        (tmp / "b").write_bytes(b)
        out = subprocess.run([str(exe), str(tmp / "a"), str(tmp / "b"), str(tmp / "out")], check=True, capture_output=True,
                             text=True).stdout.strip()
        return None if out == "refused" else (int(out), (tmp / "out").read_bytes())

    raised, got = run(MOD_B, OURS)
    check(got == merged(MOD_B, OURS), "the mod's table with ours merged in")
    check(raised == 1, "%d of our entries went in, not 1 (the font's)" % raised)
    check(struct.unpack_from("<II", got, 22 + 8 * 4) == (FONT_CRC, NEED), "the font's entry is not ours")
    check(struct.unpack_from("<II", got, 22 + 8 * 1) == (0x20, 250), "the mod's grown entry was lowered")
    # entries only on one side, both ways, and named ones: each the larger, sorted
    a = restbl([(5, 1), (0x20, 999), (0xFFFFFFF0, 7)], [("B", 9), ("D", 1)])
    b = restbl([(1, 3), (0x20, 10), (0x30, 4)], [("A", 2), ("B", 10), ("C", 3)])
    raised, got = run(a, b)
    check(got == merged(a, b) and raised == 5, "entries on one side only, named ones (%d raised)" % raised)
    raised, got = run(restbl([]), b)
    check(got == b and raised == 6, "an empty mod table takes all of ours")
    # tables it cannot merge
    for what, mod, ours in (("not a RESTBL", restbl([(1, 1)], magic=b"RESTBX"), OURS),
                            ("a wrong length", MOD_B + b"\0", OURS),
                            ("a short table", b"RESTBL" + bytes(10), OURS),
                            ("other name fields", restbl([(1, 1)], name_size=128), OURS),
                            ("hashed entries out of order", restbl([(2, 1), (1, 1)]), OURS),
                            ("a hashed entry twice", restbl([(1, 1), (1, 2)]), OURS),
                            ("named entries out of order", MOD_B, restbl([], [("B", 1), ("A", 1)]))):
        check(run(mod, ours) is None, "%s was merged" % what)
    print("ok: merge_restbl: the larger entry of each file, entries of one side kept, sorted; 7 unmergeable tables refused")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source", type=Path, default=ROOT / "host", help="host source directory to exercise")
    a = p.parse_args()
    src = (a.source / "prompts.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="mods-size-table-") as tmp:
        merge_checks(a.cc, src, Path(tmp))


if __name__ == "__main__":
    main()
