"""Game-free checks of the builder's side of Link's colours (nx2/link_look_assets.py), on a made-up RomFS (a small zstd dictionary, one-texture
BNTX files, BFRES-like models with a string pool and material texture lists, a size table): no game data, no GPU.

- XXH64 against published values and against the renderer's (gpu/vk/astc_reuse.h, compiled), the texture formats against the paint code's FormatOf, the
  tones against coop_look_paint.h's enum, and the recipe table read by the renderer's own parser (gpu/vk/link_look_recipes.h);
- the recipe lines (look/recipes.txt), a model's private copy (the shared texture's name changed in place, nothing else), a texture's private copy (the
  name in the BNTX and its string dictionary, one marked byte), a copy never in the recipe table, the size table's row for the new file
  (look/sizes.txt, which nx2/prompt_assets.py carries into prompts/rsizetable.zs);
- the same bytes twice, nothing written into the RomFS, refusals that say why and leave nothing behind, a failure that stays inside main(), the stamp;
- nx2/prompt_assets.py's extra size rows, and that nx2/make_game.py runs both.

python -I -B tests/test_link_look_assets.py [--cxx g++]
"""
import argparse
import contextlib
import hashlib
import io
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest import mock

RUN_ALL_ARGS = ["--cxx", "g++"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))   # (python -I leaves the check's own folder, and nx2, off the path)
CXX = "g++"

import zstandard  # noqa: E402
import link_look_assets as L  # noqa: E402

TILE, TILE_NEW = "Tile_A_Alb", "Tile_L_Alb"   # the tile Link and an NPC share, and the private copy's name
VEST = "Vest_Player_Alb"                        # Link's own
PLAIN, MISSING = "Plain_Alb", "Missing_Alb"     # a format the paint code cannot recolour, a texture the game lacks
NPC, LINK, OTHER = "Npc_Test.Npc_Test", "Player_Test.Player_Test", "Item_Test.Item_Test"
PLAN = L.Plan(tunic=(TILE, VEST, PLAIN, MISSING), renames={TILE: TILE_NEW}, copied=(NPC,), link_own=(LINK,))


# ---------------------------------------------------------------- made-up game files

def rnd(seed, n):
    r = random.Random(seed)
    return bytes(r.randrange(256) for _ in range(n))


def sarc(name, content):
    """a SARC of one file (the little-endian layout nx2/prompt_assets.py and text_assets.py read)"""
    names = name.encode() + b"\0"
    names += b"\0" * (-len(names) % 4)
    start = 0
    node = struct.pack("<IIII", 0, 0x01000000, start, start + len(content))
    sfat = b"SFAT" + struct.pack("<HHI", 12, 1, 0x65) + node
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0) + names
    head = 0x14
    data_at = (head + len(sfat) + len(sfnt) + 0xff) & ~0xff
    body = sfat + sfnt
    body += b"\0" * (data_at - head - len(body))
    return b"SARC" + struct.pack("<HHIIHH", head, 0xFEFF, data_at + len(content), data_at, 0x100, 0) + body + content


def dictionary():
    r = random.Random(1)
    samples = [(b"Model text %d with some words and a name %d " % (i, r.randrange(1000))) * 6 for i in range(500)]
    return zstandard.train_dictionary(2048, samples, dict_id=1)


def ref_bit(name):
    """a one-name _DIC's node: the first set bit of the name counted from the end of the string (the BNTX's patricia trie), by the plain
    bit loop: what 20,667 of the game's BNTX files show"""
    bits = "".join(format(c, "08b") for c in name.encode())   # (the most significant bit of the first character first)
    return len(bits) - 1 - bits.rindex("1")


def make_bntx(name, fmt, w, h, image):
    """a BNTX of one texture, laid out as the game's (container tag Ounc: the image's size at BRTI+0x50)"""
    n = name.encode()
    str_at = 0x1b8
    dic_at = (str_at + 2 + len(n) + 1 + 7) & ~7
    brti_at = (dic_at + 40 + 7) & ~7
    mips_at = brti_at + 0x100
    rlt_at = (0x1000 + len(image) + 0x1f) & ~0x1f
    b = bytearray(rlt_at + 0x20)
    b[0:4], b[8:12], b[12:14], b[14], b[15] = b"BNTX", bytes([1, 1, 4, 0]), b"\xff\xfe", 0x0c, 0x40
    struct.pack_into("<IHHII", b, 0x10, str_at + 2, 0, 0x1a0, rlt_at, len(b))
    b[0x20:0x24] = b"Ounc"
    struct.pack_into("<IQQQI", b, 0x24, 1, 0x98, 0xff0, dic_at, 0x58)
    struct.pack_into("<Q", b, 0x98, brti_at)
    b[0x1a0:0x1a4] = b"_STR"
    struct.pack_into("<IQII", b, 0x1a4, 0x58, 0x58, 1, 0)
    struct.pack_into("<H", b, str_at, len(n))
    b[str_at + 2:str_at + 2 + len(n)] = n
    b[dic_at:dic_at + 4] = b"_DIC"
    struct.pack_into("<I", b, dic_at + 4, 1)
    struct.pack_into("<IHHQ", b, dic_at + 8, 0xFFFFFFFF, 1, 0, 0x1b4)
    struct.pack_into("<IHHQ", b, dic_at + 24, ref_bit(name), 0, 1, str_at)
    b[brti_at:brti_at + 4] = b"BRTI"
    struct.pack_into("<IQ", b, brti_at + 4, 0x100, 0x100)
    struct.pack_into("<BBHHHIIIIIIII", b, brti_at + 0x10, 9, 2, 0, 0, 1, 1, fmt, 0x21, w, h, 1, 1, 4)
    struct.pack_into("<I", b, brti_at + 0x50, len(image))
    struct.pack_into("<Q", b, brti_at + 0x60, str_at)
    struct.pack_into("<Q", b, brti_at + 0x70, mips_at)
    struct.pack_into("<Q", b, mips_at, 0x1000)
    b[0xff0:0xff4] = b"BRTD"
    struct.pack_into("<IQ", b, 0xff4, 0, len(image) + 0x10)
    b[0x1000:0x1000 + len(image)] = image
    b[rlt_at:rlt_at + 4] = b"_RLT"
    return bytes(b)


def make_bfres(materials, extra_strings=(), stray=None):
    """a BFRES-like model: FMATs (each its texture names), a string pool (u16 length, the string, NUL, padded to 2), filler. stray: a name that
    something else than a material points at (a place the renamer must not touch)"""
    pool_strings = [""]
    for names in materials:
        for s in ["Mt_Material"] + list(names):
            if s not in pool_strings:
                pool_strings.append(s)
    pool_strings += [s for s in extra_strings if s not in pool_strings]
    arrays_at = 0x100 + 0xb0 * len(materials)
    n_slots = sum(len(m) for m in materials)
    stray_at = arrays_at + 8 * n_slots
    pool_at = stray_at + 16
    pool, at_of = b"", {}
    for s in pool_strings:
        at_of[s] = pool_at + len(pool)
        e = struct.pack("<H", len(s)) + s.encode() + b"\0"
        pool += e + b"\0" * (len(e) % 2)
    filler = b"".join(b"filler %d, the model's other data. " % i for i in range(300))
    b = bytearray(pool_at + len(pool) + len(filler))
    b[0:8], b[8:12], b[12:14], b[14] = b"FRES    ", bytes([0, 4, 10, 0]), b"\xff\xfe", 0x0c
    struct.pack_into("<I", b, 0x1c, len(b))
    struct.pack_into("<QI", b, 0xd0, pool_at, len(pool))
    slot = arrays_at
    for i, names in enumerate(materials):
        f = 0x100 + 0xb0 * i
        b[f:f + 8] = b"FMAT\x01\0\0\0"
        struct.pack_into("<QQ", b, f + 8, at_of["Mt_Material"], 0)
        struct.pack_into("<Q", b, f + 0x20, slot)
        b[f + 0xa2], b[f + 0xa3] = len(names), len(names)
        for s in names:
            struct.pack_into("<Q", b, slot, at_of[s])
            slot += 8
    if stray:
        struct.pack_into("<Q", b, stray_at, at_of[stray])
    b[pool_at:pool_at + len(pool)] = pool
    b[pool_at + len(pool):] = filler
    return bytes(b)


def restbl(paths, sizes, named=(), name_size=160):
    entries = sorted((zlib.crc32(p.encode()), s) for p, s in zip(paths, sizes))
    out = struct.pack("<6sIIII", b"RESTBL", 1, name_size, len(entries), len(named)) + b"".join(struct.pack("<II", c, s) for c, s in entries)
    return out + b"".join(n.encode().ljust(name_size, b"\0") + struct.pack("<I", s) for n, s in named)


def table_entries(t):
    n = struct.unpack_from("<I", t, 14)[0]
    return dict(struct.unpack_from("<II", t, 22 + 8 * i) for i in range(n))


class Game:
    """a made-up RomFS in a temp folder, and what is in it"""

    def __init__(self, root, plan=PLAN, with_dictionary=True):
        self.root, self.plan = Path(root) / "romfs", plan
        self.dict = dictionary()
        z, zd = zstandard.ZstdCompressor(level=3, write_content_size=True), zstandard.ZstdCompressor(level=3, dict_data=self.dict, write_content_size=True)
        self.images = {TILE: rnd(1, 128), VEST: rnd(2, 64), PLAIN: rnd(3, 64)}
        self.fmts = {TILE: 0x1a06, VEST: 0x1c06, PLAIN: 0x2501}   # BC1 sRGB, BC3 sRGB, RGBA8 UNORM
        self.sizes = {TILE: (16, 16), VEST: (8, 8), PLAIN: (4, 4)}
        self.bntx = {n: make_bntx(n, self.fmts[n], *self.sizes[n], self.images[n]) for n in self.images}
        mats = {NPC: [[TILE, "Other_Rgh"], ["Npc_Skin_Alb"]], LINK: [[TILE, VEST, "Other_Rgh"]], OTHER: [["Item_Alb"]]}
        self.models = {m: make_bfres(ms) for m, ms in mats.items()}
        files = {}
        if with_dictionary:
            files["Pack/ZsDic.pack.zs"] = z.compress(sarc("zs.zsdic", self.dict.as_bytes()))
        for n, data in self.bntx.items():
            files["Tex/%s.bntx.zs" % n] = z.compress(data)
        for m, data in self.models.items():
            files["Model/%s.bfres.zs" % m] = zd.compress(data)
        paths = ["Tex/%s.bntx" % n for n in self.images] + ["Model/%s.bfres" % m for m in self.models] + ["Tex/Other_Rgh.bntx", "Tex/Npc_Skin_Alb.bntx"]
        sizes = [len(self.bntx[n]) + 280 for n in self.images] + [len(d) + 5000 for d in self.models.values()] + [4000, 5000]
        self.table = restbl(paths, sizes, named=[("Collide/A", 50)])
        files["System/Resource/ResourceSizeTable.Test.rsizetable.zs"] = z.compress(self.table)
        for rel, data in files.items():
            p = self.root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)

    def unzs(self, path, use_dict=False):
        d = zstandard.ZstdDecompressor(dict_data=self.dict) if use_dict else zstandard.ZstdDecompressor()
        return d.decompress(Path(path).read_bytes())

    def digest(self):
        h = hashlib.sha256()
        for p in sorted(self.root.rglob("*")):
            h.update(str(p.relative_to(self.root)).encode() + (p.read_bytes() if p.is_file() else b"/"))
        return h.hexdigest()


def tree(folder):
    return {str(p.relative_to(folder)).replace(os.sep, "/"): p.read_bytes() for p in sorted(Path(folder).rglob("*")) if p.is_file()}


def diff_at(a, b):
    assert len(a) == len(b), (len(a), len(b))
    return [i for i in range(len(a)) if a[i] != b[i]]


def quiet(fn, *a, **k):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
        r = fn(*a, **k)
    return r, out.getvalue()


# ---------------------------------------------------------------- the renderer's side, compiled

HARNESS = r'''#include "gpu/vk/astc_reuse.h"
#include "gpu/vk/link_look_recipes.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
// argv[1]: a recipe table; argv[2..]: files whose XXH64 (seed 0) is printed
int main(int argc, char** argv) {
    for (uint32_t k = 0; k < 256; k++) {
        const auto f = CoopLookPaint::FormatOf((k << 8) | 6);
        std::printf("format %u %s\n", k, !f ? "none" : *f == CoopLookPaint::Format::bc1 ? "bc1" : *f == CoopLookPaint::Format::bc3 ? "bc3" : "astc");
    }
    std::printf("tones %u\n", (unsigned)mkwvk::link_look::kTunicTones);
    std::ifstream t(argv[1], std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
    const auto table = mkwvk::link_look::parse_recipes(text);
    std::printf("recipes %zu problems %zu\n", table.recipes.size(), table.problems.size());
    for (const auto& p : table.problems) std::printf("problem %s\n", p.c_str());
    for (const auto& r : table.recipes)
        std::printf("recipe %016llx %llu %u %u %d %u %s\n", (unsigned long long)r.hash, (unsigned long long)r.size, r.width, r.height, (int)r.format, r.tones,
                    r.name.c_str());
    for (int i = 2; i < argc; i++) {
        std::ifstream f(argv[i], std::ios::binary);
        const std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::printf("xxh64 %s %016llx\n", argv[i], (unsigned long long)astc_reuse::xxh64((const uint8_t*)d.data(), d.size(), 0));
    }
    return 0;
}
'''


class Fixed(unittest.TestCase):
    """the pieces that need no game folder"""

    def test_xxh64_published_values(self):
        for data, want in ((b"", 0xEF46DB3751D8E999), (b"a", 0xD24EC4F1A98C6E5B), (b"abc", 0x44BC2CF5AD770999),
                           (b"The quick brown fox jumps over the lazy dog", 0x0B242D361FDA71BC)):
            self.assertEqual(L.xxh64(data), want, data)

    def test_tones_are_the_headers(self):
        text = (ROOT / "gpu/vk/coop_look_paint.h").read_text(encoding="utf-8")
        enum = text[text.index("enum Tone"):]
        enum = enum[:enum.index("};")]
        bits = {m.group(1): int(m.group(2)) for m in re.finditer(r"\bk(\w+)\s*=\s*1u\s*<<\s*(\d+)", enum)}
        self.assertEqual(set(bits), {"Black", "Grey", "Red", "Brown", "Gold", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink"}, "the enum changed")
        self.assertEqual(L.TUNIC_TONES, (1 << bits["Green"]) | (1 << bits["Yellow"]) | (1 << bits["Cyan"]))
        self.assertEqual(L.TONE_BITS, {"green": bits["Green"], "yellow": bits["Yellow"], "cyan": bits["Cyan"]})

    def test_the_plan_is_consistent(self):
        p = L.DEFAULT_PLAN
        for old, new in p.renames.items():
            self.assertEqual(len(old), len(new), "a rename must keep every offset")
            self.assertNotEqual(old, new)
            self.assertIn(old, p.tunic, "only Link's textures are renamed")
            self.assertNotIn(new, p.tunic)
        self.assertFalse(set(p.copied) & set(p.link_own), "Link's own models are never copied: they follow his colour")
        self.assertTrue(all(m.startswith("Player_") for m in p.link_own if m.startswith("Player")))
        self.assertEqual(len(set(p.tunic)), len(p.tunic))
        self.assertEqual(len(set(p.copied)), len(p.copied))


class Renderer(unittest.TestCase):
    """the generator against the renderer's own code, compiled (the harness above)"""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="link-look-assets-")
        tmp = Path(cls.tmp.name)
        (tmp / "harness.cpp").write_text(HARNESS, encoding="utf-8")
        cls.exe = tmp / "harness"
        subprocess.run([CXX, "-std=c++20", "-O1", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(tmp / "harness.cpp"),
                        str(ROOT / "gpu/vk/coop_look_paint.cpp"), "-o", str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_harness(self, recipes, *files):
        out = subprocess.run([str(self.exe), str(recipes), *map(str, files)], check=True, capture_output=True, text=True).stdout
        return out.splitlines()

    def test_xxh64_is_the_renderers(self):
        sizes = [0, 1, 3, 4, 7, 8, 9, 31, 32, 33, 63, 64, 65, 100, 1000, 4096, 351744, 790016]
        files = []
        for i, n in enumerate(sizes):
            f = Path(self.tmp.name) / ("blob%d" % i)
            f.write_bytes(rnd(100 + i, n))
            files.append(f)
        recipes = Path(self.tmp.name) / "none.txt"
        recipes.write_text(L.RECIPES_HEAD + "\n", encoding="utf-8")
        got = {l.split()[1]: int(l.split()[2], 16) for l in self.run_harness(recipes, *files) if l.startswith("xxh64 ")}
        for f in files:
            self.assertEqual(L.xxh64(f.read_bytes()), got[str(f)], "%d bytes" % f.stat().st_size)

    def test_formats_are_the_paint_codes(self):
        recipes = Path(self.tmp.name) / "none.txt"
        recipes.write_text(L.RECIPES_HEAD + "\n", encoding="utf-8")
        want = {int(l.split()[1]): l.split()[2] for l in self.run_harness(recipes) if l.startswith("format ")}
        self.assertEqual(len(want), 256)
        for kind in range(256):
            self.assertEqual(L.paint_format((kind << 8) | 6) or "none", want[kind], "format kind %#x" % kind)
        for fmt in (0x1a01, 0x1a06, 0x1c01, 0x1c06, 0x2d01, 0x3a06, 0x2501, 0x3b06, 0x1b06, 0x00012345):
            self.assertEqual(L.paint_format(fmt) or "none", want.get(fmt >> 8, "none"), hex(fmt))

    def test_tones_are_the_renderers(self):
        recipes = Path(self.tmp.name) / "none.txt"
        recipes.write_text(L.RECIPES_HEAD + "\n", encoding="utf-8")
        tones = [l for l in self.run_harness(recipes) if l.startswith("tones ")]
        self.assertEqual(tones, ["tones %d" % L.TUNIC_TONES])

    def test_the_renderers_parser_reads_our_table(self):
        with tempfile.TemporaryDirectory() as t:
            game, out = Game(t), Path(t) / "game"
            quiet(L.make, str(game.root), str(out), PLAN)
            lines = self.run_harness(out / "look/recipes.txt")
            self.assertIn("recipes 2 problems 0", lines)
            r = {l.split()[-1]: l.split() for l in lines if l.startswith("recipe ")}
            self.assertEqual(set(r), {TILE, VEST})
            self.assertEqual(r[TILE][1:7], ["%016x" % L.xxh64(game.images[TILE]), "128", "16", "16", "0", str(L.TUNIC_TONES)])   # bc1
            self.assertEqual(r[VEST][1:7], ["%016x" % L.xxh64(game.images[VEST]), "64", "8", "8", "1", str(L.TUNIC_TONES)])   # bc3


class Generator(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="link-look-assets-")
        self.addCleanup(self.tmp.cleanup)
        self.game = Game(self.tmp.name)
        self.out = Path(self.tmp.name) / "game"
        self.mod = self.out / "mods" / L.MOD / "romfs"

    def make(self, out=None, game=None, plan=PLAN):
        return quiet(L.make, str((game or self.game).root), str(out or self.out), plan)

    def test_recipe_lines(self):
        _, log = self.make()
        lines = (self.out / "look/recipes.txt").read_text(encoding="utf-8").split("\n")
        self.assertEqual(lines[0], "# longshot link look recipes 1")
        self.assertEqual(lines[-1], "")
        body = [l for l in lines[1:] if l and not l.startswith("#")]
        self.assertEqual(body, [
            "tunic %016x 128 16 16 bc1 %d %s" % (L.xxh64(self.game.images[TILE]), L.TUNIC_TONES, TILE),
            "tunic %016x 64 8 8 bc3 %d %s" % (L.xxh64(self.game.images[VEST]), L.TUNIC_TONES, VEST)])
        self.assertIn(PLAIN, log)   # (left out, and said why)
        self.assertIn(MISSING, log)
        self.assertNotIn("\r", (self.out / "look/recipes.txt").read_text(encoding="utf-8", errors="replace").replace("\n", ""))

    def test_a_model_copy_differs_only_at_the_renamed_name(self):
        self.make()
        path = self.mod / ("Model/%s.bfres.zs" % NPC)
        frame = path.read_bytes()
        fp = zstandard.get_frame_parameters(frame)
        orig = (self.game.root / ("Model/%s.bfres.zs" % NPC)).read_bytes()
        ofp = zstandard.get_frame_parameters(orig)
        self.assertEqual((fp.dict_id, fp.content_size, fp.has_checksum), (ofp.dict_id, ofp.content_size, ofp.has_checksum), "the frame is made as the game's")
        copy, old = self.game.unzs(path, True), self.game.models[NPC]
        at = old.find(TILE.encode())
        changed = diff_at(old, copy)
        self.assertEqual(len(copy), len(old))
        self.assertEqual(copy[at:at + len(TILE)], TILE_NEW.encode())
        self.assertEqual(changed, [at + i for i in range(len(TILE)) if TILE[i] != TILE_NEW[i]], "only the name's own letters may change")
        self.assertEqual(copy.count(TILE.encode()), 0)
        self.assertEqual(copy.count(TILE_NEW.encode()), 1)
        self.assertNotIn("Model/%s.bfres.zs" % LINK, tree(self.mod), "Link's own models are not copied")

    def test_a_texture_copy_differs_in_the_name_and_one_byte(self):
        self.make()
        path = self.mod / ("Tex/%s.bntx.zs" % TILE_NEW)
        copy, old = self.game.unzs(path), self.game.bntx[TILE]
        self.assertEqual(zstandard.get_frame_parameters(path.read_bytes()).dict_id, 0, "a texture's frame has no dictionary, as the game's")
        t, = L.parse_bntx(old)
        name_at = old.find(TILE.encode())
        last = t["offset"] + t["size"] - 1
        want = [name_at + i for i in range(len(TILE)) if TILE[i] != TILE_NEW[i]] + [last]
        changed = diff_at(old, copy)
        self.assertEqual(changed, want, "the name's own letters and the image's last byte, nothing else")
        self.assertEqual(copy[last], old[last] ^ 1, "the image's last byte is flipped")
        n, = L.parse_bntx(copy)
        self.assertEqual((n["name"], n["fmt"], n["width"], n["height"], n["size"], n["offset"]), (TILE_NEW, 0x1a06, 16, 16, 128, 0x1000))
        self.assertEqual(copy.count(TILE.encode()), 0)

    def test_the_texture_dictionary_follows_the_name(self):
        # a name whose last character has another lowest set bit: the one-name dictionary's node must be what a BNTX of that name has
        old = make_bntx("Tile_A_Alb", 0x1a06, 16, 16, rnd(1, 128))
        self.assertEqual([ref_bit(n) for n in ("Tile_A_Alb", "Tile_L_Alb", "Tile_A_Alc", "Tile_A_Alp", "Tile_A_Al\x10")], [1, 1, 0, 4, 4])
        for new in ("Tile_L_Alb", "Tile_A_Alc", "Tile_A_Alp", "Tile_A_Al\x10"):
            got = L.rename_texture(old, "Tile_A_Alb", new)
            want = make_bntx(new, 0x1a06, 16, 16, rnd(1, 128))
            self.assertEqual(got, want, new)
        # a BNTX whose dictionary is not the one-name kind the build knows is refused, not renamed blindly
        bad = bytearray(old)
        dic = struct.unpack_from("<Q", bad, 0x38)[0]
        struct.pack_into("<I", bad, dic + 24, 7)
        with self.assertRaises(L.LookError):
            L.rename_texture(bytes(bad), "Tile_A_Alb", "Tile_L_Alb")

    def test_a_copy_is_never_in_the_recipe_table(self):
        self.make()
        recipes = [l.split() for l in (self.out / "look/recipes.txt").read_text(encoding="utf-8").split("\n") if l.startswith("tunic ")]
        hashes, names = {r[1] for r in recipes}, {r[7] for r in recipes}
        for rel, data in tree(self.mod).items():
            if rel.startswith("Tex/"):
                t, = L.parse_bntx(self.game.unzs(self.mod / rel))
                img = self.game.unzs(self.mod / rel)[t["offset"]:t["offset"] + t["size"]]
                self.assertNotIn("%016x" % L.xxh64(img), hashes, rel)
                self.assertNotIn(t["name"], names, rel)
            if rel.startswith("Model/"):
                model = self.game.unzs(self.mod / rel, True)
                for n in names:
                    self.assertNotIn(n.encode(), model, "%s still names a texture of Link's: %s" % (rel, n))

    def test_the_size_table_row_for_the_new_file(self):
        self.make()
        rows = (self.out / "look/sizes.txt").read_text(encoding="utf-8").split("\n")
        self.assertEqual([r for r in rows if r and not r.startswith("#")], ["Tex/%s.bntx %d" % (TILE_NEW, len(self.game.bntx[TILE]) + 280)])
        self.assertNotIn(zlib.crc32(("Tex/%s.bntx" % TILE_NEW).encode()), table_entries(self.game.table), "the new name is the game's own already")

    def test_only_what_the_contract_names_is_written(self):
        self.make()
        self.assertEqual(sorted(tree(self.out)), sorted([
            "look/recipes.txt", "look/sizes.txt", "look/stamp.json",
            "mods/%s/romfs/Model/%s.bfres.zs" % (L.MOD, NPC), "mods/%s/romfs/Tex/%s.bntx.zs" % (L.MOD, TILE_NEW)]))

    def test_same_bytes_twice_and_nothing_rewritten(self):
        self.make()
        first = tree(self.out)
        other = Path(self.tmp.name) / "again"
        self.make(out=other)
        self.assertEqual(first, tree(other), "deterministic: another folder gets the same bytes")
        stat = {p: p.stat().st_mtime_ns for p in self.out.rglob("*") if p.is_file()}
        _, log = self.make()
        self.assertEqual(first, tree(self.out))
        self.assertEqual(stat, {p: p.stat().st_mtime_ns for p in self.out.rglob("*") if p.is_file()}, "unchanged: no file touched")
        self.assertIn("unchanged", log)

    def test_the_stamp_follows_the_inputs_and_the_outputs(self):
        self.make()
        first = tree(self.out)
        # a changed input regenerates
        model = self.game.root / ("Model/%s.bfres.zs" % NPC)
        zd = zstandard.ZstdCompressor(level=3, dict_data=self.game.dict, write_content_size=True)
        model.write_bytes(zd.compress(make_bfres([[TILE, "Other_Rgh"], ["Npc_Skin_Alb", "Extra_Alb"]])))
        _, log = self.make()
        self.assertNotIn("unchanged", log)
        self.assertNotEqual(first[next(k for k in first if k.endswith("%s.bfres.zs" % NPC))], tree(self.out)[next(k for k in first if k.endswith("%s.bfres.zs" % NPC))])
        # a changed output regenerates
        (self.mod / ("Tex/%s.bntx.zs" % TILE_NEW)).write_bytes(b"not what was made")
        _, log = self.make()
        self.assertNotIn("unchanged", log)
        self.assertNotEqual((self.mod / ("Tex/%s.bntx.zs" % TILE_NEW)).read_bytes(), b"not what was made")

    def test_nothing_is_written_into_the_romfs(self):
        before = self.game.digest()
        self.make()
        self.assertEqual(before, self.game.digest())
        self.make()
        self.assertEqual(before, self.game.digest())

    def test_a_stale_mod_folder_is_replaced_whole(self):
        stale = self.mod / "Model/Gone.Gone.bfres.zs"
        stale.parent.mkdir(parents=True)
        stale.write_bytes(b"from an earlier build")
        self.make()
        self.assertFalse(stale.exists())
        self.assertFalse((self.out / "mods" / (".%s.new" % L.MOD)).exists(), "no staging folder left")

    def test_other_mods_are_left_alone(self):
        other = self.out / "mods" / "01-someone" / "romfs" / "x.txt"
        other.parent.mkdir(parents=True)
        other.write_text("theirs")
        self.make()
        self.assertEqual(other.read_text(), "theirs")

    # ---- refusals: say why, leave nothing behind

    def refused(self, game, plan=PLAN, expect=""):
        # an earlier build's files must go too
        self.make()
        before = tree(self.out)
        self.assertTrue(before)
        r, log = quiet(L.main, ["--romfs", str(game.root), "--out", str(self.out)], plan)
        self.assertEqual(r, 1)
        self.assertIn(expect, log)
        self.assertEqual(tree(self.out), {}, "a refusal leaves no recipes and no copies: the game is the game's")
        return log

    def test_refuses_without_the_zstd_dictionary(self):
        g = Game(Path(self.tmp.name) / "nodict", with_dictionary=False)
        self.refused(g, expect="Pack/ZsDic.pack.zs")

    def test_refuses_when_none_of_the_textures_can_be_recoloured(self):
        g = Game(Path(self.tmp.name) / "plain")
        self.refused(g, plan=L.Plan(tunic=(PLAIN, MISSING), renames={}, copied=(), link_own=()), expect="none of Link's tunic textures")

    def test_refuses_a_size_table_without_the_shared_textures_row(self):
        g = Game(Path(self.tmp.name) / "notable")
        t = g.root / "System/Resource/ResourceSizeTable.Test.rsizetable.zs"
        t.write_bytes(zstandard.ZstdCompressor().compress(restbl(["Tex/Other.bntx"], [5])))
        self.refused(g, expect="size table")

    def left_alone(self, name, model, why):
        g = Game(Path(self.tmp.name) / name)
        zd = zstandard.ZstdCompressor(level=3, dict_data=g.dict, write_content_size=True)
        (g.root / ("Model/%s.bfres.zs" % NPC)).write_bytes(zd.compress(model))
        self.make()   # (an earlier build's copies must go)
        _, log = self.make(game=g)
        self.assertIn(NPC, log)
        self.assertIn(why, log)
        self.assertTrue((self.out / "look/recipes.txt").exists(), "the recipes do not depend on the copies")
        self.assertEqual(sorted(tree(self.out / "mods")), [], "no model copied: no mod folder")
        self.assertFalse((self.out / "look/sizes.txt").exists(), "and no size row for a file that is not there")

    def test_a_model_that_uses_the_name_outside_its_materials_is_left_alone_and_said(self):
        self.left_alone("stray", make_bfres([[TILE]], stray=TILE), "not a material's texture")

    def test_a_model_that_has_no_such_texture_is_left_alone_and_said(self):
        self.left_alone("unused", make_bfres([["Npc_Skin_Alb"]]), "does not name")

    def test_a_name_the_game_has_is_refused(self):
        g = Game(Path(self.tmp.name) / "taken")
        z = zstandard.ZstdCompressor(level=3, write_content_size=True)
        (g.root / ("Tex/%s.bntx.zs" % TILE_NEW)).write_bytes(z.compress(g.bntx[PLAIN]))
        self.refused(g, expect=TILE_NEW)

    def test_link_models_are_never_copied(self):
        with self.assertRaises(L.LookError):
            L.Plan(tunic=(TILE,), renames={TILE: TILE_NEW}, copied=(NPC, LINK), link_own=(LINK,)).check()
        with self.assertRaises(L.LookError):
            L.Plan(tunic=(TILE,), renames={TILE: TILE + "x"}, copied=(NPC,), link_own=()).check()   # (another length)
        with self.assertRaises(L.LookError):
            L.Plan(tunic=(TILE,), renames={VEST: TILE_NEW}, copied=(NPC,), link_own=()).check()   # (not one of Link's)

    def test_a_copied_model_that_names_another_texture_of_links_is_left_alone_and_said(self):
        self.left_alone("twice", make_bfres([[TILE, VEST]]), VEST)

    # ---- the wiring

    def test_main_never_raises(self):
        for bad in (RuntimeError("boom"), OSError("disk full"), KeyError("x"), ValueError("bad")):
            with mock.patch.object(L, "make", side_effect=bad):
                r, log = quiet(L.main, ["--romfs", str(self.game.root), "--out", str(self.out)])
            self.assertEqual(r, 1)
            self.assertIn(type(bad).__name__, log)
        r, log = quiet(L.main, ["--romfs", str(Path(self.tmp.name) / "nowhere"), "--out", str(self.out)])
        self.assertEqual(r, 1)
        self.assertTrue(log)

    def test_main_leaves_nothing_after_an_unexpected_failure(self):
        self.make()
        with mock.patch.object(L, "write_mod", side_effect=OSError("disk full")):
            r, _ = quiet(L.main, ["--romfs", str(self.game.root), "--out", str(self.out), "--force"], PLAN)
        self.assertEqual(r, 1)
        self.assertEqual(tree(self.out), {})

    def test_main_prints_one_summary_line(self):
        r, log = quiet(L.main, ["--romfs", str(self.game.root), "--out", str(self.out)], PLAN)
        self.assertEqual(r, 0)
        self.assertRegex(log, r"link look: 2 recipes, 1 model copies and 1 texture copies \(\d+ bytes\)")


class ExtraSizes(unittest.TestCase):
    """nx2/prompt_assets.py carries look/sizes.txt's rows into prompts/rsizetable.zs, which host/prompts.c merges into a winning mod's table"""

    @classmethod
    def setUpClass(cls):
        import prompt_assets
        cls.P = prompt_assets

    def table(self, tmp, paths, sizes, named=()):
        folder = Path(tmp) / "System/Resource"
        folder.mkdir(parents=True)
        (folder / "ResourceSizeTable.Test.rsizetable.zs").write_bytes(zstandard.ZstdCompressor().compress(restbl(paths, sizes, named)))

    def size_table(self, tmp, game, font, extra):
        r = self.P.size_table(tmp, b"", game, font, extra)
        return None if r is None else r

    FONTPATH = "Font2/Scalable/External.Nin_Ounce_NVN2.bfotf"

    def test_the_rows_go_in_where_the_crc_sorts_and_the_named_part_stays(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.table(tmp, [self.FONTPATH, "Tex/A.bntx", "Tex/B.bntx"], [1000, 10, 20], named=[("Collide/A", 50)])
            t = self.size_table(tmp, 700, 700, [("Tex/New.bntx", 356744)])   # (the font fits: no raise, only our row)
            self.assertIsNotNone(t, "written even when the font needs no raise")
            e = table_entries(t)
            self.assertEqual(e[zlib.crc32(b"Tex/New.bntx")], 356744)
            self.assertEqual(len(e), 4)
            self.assertEqual([c for c in e], sorted(e), "sorted by CRC as the game's table is")
            self.assertEqual(e[zlib.crc32(self.FONTPATH.encode())], 1000, "the font's row untouched")
            self.assertEqual(t[22 + 8 * 4:], b"Collide/A".ljust(160, b"\0") + struct.pack("<I", 50))
            self.assertEqual(struct.unpack_from("<IIII", t, 6), (1, 160, 4, 1))

    def test_a_row_the_table_has_is_raised_never_lowered(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.table(tmp, [self.FONTPATH, "Tex/A.bntx"], [1000, 100])
            t = self.size_table(tmp, 700, 700, [("Tex/A.bntx", 500)])
            self.assertEqual(table_entries(t)[zlib.crc32(b"Tex/A.bntx")], 500)
            self.assertIsNone(self.size_table(tmp, 700, 700, [("Tex/A.bntx", 50)]), "nothing to change: no table of ours (as before)")

    def test_the_fonts_raise_and_our_rows_together(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.table(tmp, [self.FONTPATH, "Tex/A.bntx"], [1000, 100])
            e = table_entries(self.size_table(tmp, 700, 900, [("Tex/New.bntx", 5)]))
            self.assertEqual(e[zlib.crc32(self.FONTPATH.encode())], 1200)
            self.assertEqual(e[zlib.crc32(b"Tex/New.bntx")], 5)

    def test_no_rows_is_the_old_behaviour(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.table(tmp, [self.FONTPATH], [1000])
            self.assertIsNone(self.size_table(tmp, 700, 700, ()))
            self.assertIsNone(self.size_table(tmp, 700, 700, None))
            self.assertEqual(table_entries(self.size_table(tmp, 700, 900, ()))[zlib.crc32(self.FONTPATH.encode())], 1200)

    def test_the_rows_file_is_read_leniently(self):
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / "sizes.txt"
            f.write_text("# rows\n\nTex/B.bntx 20\nTex/A.bntx 10\nbroken\nTex/C.bntx x\nTex/A.bntx 30\n", encoding="utf-8")
            r, log = quiet(self.P.read_extra_sizes, str(f))
            self.assertEqual(r, [("Tex/A.bntx", 30), ("Tex/B.bntx", 20)], "sorted, the larger of a path given twice")
            self.assertIn("broken", log)
            r, log = quiet(self.P.read_extra_sizes, str(Path(tmp) / "none.txt"))
            self.assertEqual(r, [])

    def test_the_stamp_has_the_rows_only_when_there_are_some(self):
        src = (ROOT / "nx2/prompt_assets.py").read_text(encoding="utf-8")
        self.assertIn('--extra-sizes', src)
        self.assertRegex(src, r'if extra:[^\n]*\n\s*key\["look sizes"\] = extra')
        self.assertRegex(src, r"size_table\(a\.romfs, dictionary, len\(game_font\), len\(font\), extra\)")


class Wiring(unittest.TestCase):
    """nx2/make_game.py runs the generator before the prompts, and drops the copies when the prompts could not carry their size row"""

    def test_make_game_runs_it_like_the_other_assets(self):
        src = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        call = re.search(r'if run\(PY \+ \[os\.path\.join\(HERE, "link_look_assets\.py"\), "--romfs", romfs, "--out", out\], check=False, output=sys\.stderr\):\n(.*?)\n    # ', src, re.S)
        self.assertIsNotNone(call, "make_game.py must run link_look_assets.py with check=False")
        self.assertIn("Link's colours were not prepared", call.group(1))
        self.assertLess(src.index("link_look_assets.py"), src.index('prompt_assets.py"), "--romfs", romfs, "--out", prompts'), "before the prompts: their table carries our row")
        self.assertLess(src.index('"text_assets.py"'), src.index("link_look_assets.py"))
        self.assertIn('"--extra-sizes"', src)
        self.assertIn("link_look_assets.MOD", src, "the copies go when the prompts' table cannot carry their row")
        self.assertRegex(src, r'import link_look_assets')

    def test_the_copies_depend_on_the_prompts_table(self):
        src = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        i = src.index("rsizetable.zs")
        block = src[max(0, i - 600):i + 700]
        self.assertIn("shutil.rmtree", block)


def main():
    global CXX
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a, rest = p.parse_known_args()
    CXX = a.cxx
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
