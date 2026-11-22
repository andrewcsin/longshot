"""Game-free: a mod's images and models made into the game's files on the player's PC (host/bntx_write.c, host/bfres_edit.c,
host/mod_assets.c; assets/modding/docs/assets.md). On files made here only (no game data), checks:

- the BNTX writer (host/bntx_write.c): a file of an image made here, read back by the repository's own BNTX reader
  (nx2/texture_index.py brti_entries: its name, format, size and levels) and every level decoded by the renderer's CPU
  decoder (gpu/vk/texture_decode.cpp mkwvk_texture_decode, with suyu's unswizzle and bcdec), with that level's block
  height: R8G8B8A8 the image and its mip chain exactly (each level the 2x2 mean of the one above, sRGB ones in linear light),
  BC7 within a few steps of it; sizes that are not powers of two, nor whole blocks, nor whole GOBs;
- the layout: each level's block-linear bytes where the Switch 2's GOB puts them (the GOB's address bits, written again here
  as tests/test_texture_decode.py and nx2/prompt_assets.py gob_offset have them: bits 5 and 6 of the Tegra X1's swapped), for
  blocks of 1 to 16 GOBs, levels' block heights lowered to their rows (NVN's rule), levels one after another in whole blocks;
- the file's frame: the header (BNTX 4.1.1, "Ounc"), the string table and its one-key dictionary (the key's first set bit),
  the BRTI's fields, and the relocation table: every pointer it lists points at what it should, and no pointer is missing;
- the model rename (host/bfres_edit.c) on a BFRES made here (FRES 10.4, a model of two materials and a skeleton, a string
  pool, GPU data after it, a relocation table): the chosen textures renamed in every material, the file's own name, every
  other byte and pointer as it was; with room after the pool (the pool grows in place) and without (the strings go after
  everything, the table moves); a texture the materials do not name, version 9, two models, a cut file: refused, no crash;
- a skin (host/mod_assets.c mod_assets_skin): the copied model and the mod's PNGs made into the model under the skin's
  project and its textures <project>_<n>, each in the game texture's colour space and channels (BC7, or RGBA8 asked), sRGB
  colour for a texture the game has no file of; a PNG that is not one refused;
- a model a mod brings (host/mod_assets.c mod_assets_model_check): a BFRES 10 of one model named as its file, every texture
  its materials name the mod's or the game's, and the bones its actor's components name (every string under a key with
  "Bone" in it in the pack's BYML members, made here) that its skeleton lacks, said; refused otherwise;
- animations: a glTF made here written by longshot-mod anim (assets/modding/packages/mod-tools/lib/assets.js) and read here on its own:
  the header, two animations, each bone's base values and curves (16-bit frames, Hermite values and slopes, quaternions),
  the values sampled at each frame (linear, step, the rotation's slerp), the dictionary (every name found by the game's
  radix-tree search), every pointer in the relocation table; host/mod_assets.c's check of it against a model (the bones it
  lacks said), and of cut and damaged copies, without a crash;
- the content stage's side (host/mod_content.c, the fake game) is tests/test_mod_content.py's vectors.

    python -I tests/test_mod_assets.py [--cc gcc] [--cxx clang++]
"""
import argparse
import math
import random
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
SUYU = ROOT / "gpu" / "third_party" / "suyu"
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import texture_index  # noqa: E402  (the repository's BNTX reader: brti_entries)

MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
               "-DMINIZ_NO_TIME"]


def fail(what):
    raise SystemExit("test_mod_assets: FAIL: " + what)


def check(cond, what):
    if not cond:
        fail(what)


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bntx_write.h"
#include "bfres_edit.h"
#include "mod_assets.h"
int mkwvk_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2, const void *data,
                         uint64_t size, uint8_t *rgba);
static uint8_t *load(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static void save(const char *p, const void *b, size_t n) {
    FILE *f = fopen(p, "wb");
    fwrite(b, 1, n, f);
    fclose(f);
}
static const char *dir_in, *dir_out;
static uint8_t *rd(const char *rel, size_t *n, void *ctx) {
    (void)ctx;
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir_in, rel);
    return load(p, n);
}
static int pt(const char *rel, const uint8_t *data, size_t n, void *ctx) {
    (void)ctx;
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir_out, strrchr(rel, '/') + 1);
    save(p, data, n);
    printf("put %s %zu\n", rel, n);
    return 1;
}
static int each(const char *s, void *ctx) { printf("%s %s\n", (const char *)ctx, s); return 0; }
static char *textures;
static int has_texture(const char *name, void *ctx) {   /* (a line of the list) */
    (void)ctx;
    for (const char *l = textures; l && *l;) {
        const char *e = strchr(l, '\n');
        const size_t k = e ? (size_t)(e - l) : strlen(l);
        if (k == strlen(name) && !memcmp(l, name, k)) return 1;
        l = e ? e + 1 : NULL;
    }
    return 0;
}
int main(int argc, char **argv) {
    char why[300] = "";
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "rgba") && argc == 8) {   /* rgba <name> <format hex> <w> <h> <pixels> <out> */
        size_t n;
        uint8_t *px = load(argv[6], &n), *out;
        static const uint8_t comp[4] = {2, 3, 4, 5};
        size_t on;
        if (!bntx_from_rgba(argv[2], (uint32_t)strtoul(argv[3], 0, 16), comp, px, (uint32_t)atoi(argv[4]), (uint32_t)atoi(argv[5]), &out, &on, why, sizeof why))
            return printf("refused %s\n", why), 0;
        save(argv[7], out, on);
        return printf("ok\n"), 0;
    }
    if (!strcmp(argv[1], "tiled") && argc == 11) {   /* tiled <name> <format> <w> <h> <levels> <bh> <comp hex> <data> <out> */
        size_t n, on;
        uint8_t *d = load(argv[9], &n), *out, comp[4];
        const uint32_t c = (uint32_t)strtoul(argv[8], 0, 16);
        for (int i = 0; i < 4; i++) comp[i] = (uint8_t)(c >> (24 - 8 * i));
        if (!bntx_write_tiled(argv[2], (uint32_t)strtoul(argv[3], 0, 16), (uint32_t)atoi(argv[4]), (uint32_t)atoi(argv[5]),
                              (uint32_t)atoi(argv[6]), (uint32_t)atoi(argv[7]), comp, d, n, &out, &on, why, sizeof why))
            return printf("refused %s\n", why), 0;
        save(argv[10], out, on);
        return printf("ok\n"), 0;
    }
    if (!strcmp(argv[1], "layout") && argc == 7) {   /* layout <format> <w> <h> <levels> <bh> */
        BntxLayout L;
        if (!bntx_layout((uint32_t)strtoul(argv[2], 0, 16), (uint32_t)atoi(argv[3]), (uint32_t)atoi(argv[4]), (uint32_t)atoi(argv[5]), (uint32_t)atoi(argv[6]), &L))
            return printf("refused\n"), 0;
        for (uint32_t l = 0; l < L.levels; l++) printf("level %u %llu %llu %u\n", l, (unsigned long long)L.offset[l], (unsigned long long)L.size[l], L.bh[l]);
        printf("total %llu auto %u\n", (unsigned long long)L.total, bntx_auto_block_height((uint32_t)strtoul(argv[2], 0, 16), (uint32_t)atoi(argv[4])));
        return 0;
    }
    if (!strcmp(argv[1], "swizzle") && argc == 8) {   /* swizzle <cols> <rows> <bytes> <bh> <in> <out> */
        size_t n;
        uint8_t *in = load(argv[6], &n);
        const uint32_t cols = (uint32_t)atoi(argv[2]), rows = (uint32_t)atoi(argv[3]), bytes = (uint32_t)atoi(argv[4]), bh = (uint32_t)atoi(argv[5]);
        const uint64_t pitch = ((uint64_t)cols * bytes + 63) / 64, blk = 8ull << bh, size = pitch * (512ull << bh) * ((rows + blk - 1) / blk);
        uint8_t *out = (uint8_t *)malloc((size_t)size);
        bntx_swizzle(in, cols, rows, bytes, bh, out, size);
        save(argv[7], out, (size_t)size);
        return printf("ok\n"), 0;
    }
    if (!strcmp(argv[1], "decode") && argc == 5) {   /* decode <bntx> <level> <out>: the level as RGBA8 */
        size_t n;
        uint8_t *b = load(argv[2], &n);
        BntxInfo i;
        BntxLayout L;
        const uint32_t l = (uint32_t)atoi(argv[3]);
        if (!b || !bntx_info(b, n, &i) || !bntx_layout(i.format, i.width, i.height, i.levels, i.bh_log2, &L) || l >= i.levels)
            return printf("unread\n"), 0;
        const uint32_t w = i.width >> l ? i.width >> l : 1, h = i.height >> l ? i.height >> l : 1;
        uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4);
        const int r = mkwvk_texture_decode(i.format, w, h, L.bh[l], b + i.data + L.offset[l], L.size[l], px);
        if (r != 1) return printf("decode %d\n", r), 0;
        save(argv[4], px, (size_t)w * h * 4);
        return printf("ok %s %x %u %u %u %u %02x%02x%02x%02x\n", i.name, i.format, w, h, i.levels, i.bh_log2, i.comp[0], i.comp[1], i.comp[2], i.comp[3]), 0;
    }
    if (!strcmp(argv[1], "info") && argc == 3) {   /* info <bfres> */
        size_t n;
        uint8_t *b = load(argv[2], &n);
        BfresInfo i;
        if (!bfres_info(b, n, &i, why, sizeof why)) return printf("refused %s\n", why), 0;
        printf("info %x %d %d %d %d %s %s\n", i.version, i.models, i.materials, i.bones, i.textures, i.model, i.file);
        bfres_each_texture(b, n, each, "texture");
        bfres_each_bone(b, n, each, "bone");
        return 0;
    }
    if (!strcmp(argv[1], "rename") && argc >= 5 && argc % 2 == 1) {   /* rename <bfres> <out> <file name|-> <from> <to>... */
        size_t n, on;
        uint8_t *b = load(argv[2], &n), *out;
        const char *from[64], *to[64];
        int k = 0;
        for (int i = 5; i + 1 < argc && k < 64; i += 2) from[k] = argv[i], to[k++] = argv[i + 1];
        if (!b) b = (uint8_t *)calloc(1, 1), n = 0;
        if (!bfres_rename_textures(b, n, from, to, k, strcmp(argv[4], "-") ? argv[4] : NULL, &out, &on, why, sizeof why))
            return printf("refused %s\n", why), 0;
        save(argv[3], out, on);
        return printf("ok %zu\n", on), 0;
    }
    if (!strcmp(argv[1], "bones") && argc == 3) {   /* bones <pack>: the bones its components name */
        size_t n;
        uint8_t *p = load(argv[2], &n);
        return printf("count %d\n", mod_assets_bones_named(p, n, each, "bone")), 0;
    }
    if (!strcmp(argv[1], "model") && argc == 6) {   /* model <bfres> <fmdb> <pack|-> <textures there, one a line> */
        size_t n, pn = 0, tn;
        uint8_t *b = load(argv[2], &n), *p = strcmp(argv[4], "-") ? load(argv[4], &pn) : NULL;
        textures = (char *)load(argv[5], &tn);
        textures[tn] = 0;
        char missing[400];
        if (!mod_assets_model_check(b, n, argv[3], has_texture, NULL, p, pn, missing, sizeof missing, why, sizeof why))
            return printf("refused %s\n", why), 0;
        return printf("ok [%s]\n", missing), 0;
    }
    if (!strcmp(argv[1], "anim") && argc == 4) {   /* anim <animation file> <model|->: what it holds, the bones the model lacks */
        size_t n, mn = 0;
        uint8_t *a = load(argv[2], &n), *m = strcmp(argv[3], "-") ? load(argv[3], &mn) : NULL;
        char names[300], missing[300];
        int anims = 0;
        if (!a) a = (uint8_t *)calloc(1, 1), n = 0;
        if (!mod_assets_anim_check(a, n, m, mn, &anims, names, sizeof names, missing, sizeof missing, why, sizeof why))
            return printf("refused %s\n", why), 0;
        return printf("ok %d [%s] [%s]\n", anims, names, missing), 0;
    }
    if (!strcmp(argv[1], "skin") && argc >= 7) {   /* skin <model> <project> <fmdb> <in dir> <out dir> [<texture> <format> <file>]... */
        size_t n;
        uint8_t *m = load(argv[2], &n);
        ModContentSkin s[MOD_CONTENT_SKINS];
        int k = 0;
        for (int i = 7; i + 2 < argc + 0 && k < MOD_CONTENT_SKINS; i += 3, k++) {
            snprintf(s[k].texture, sizeof s[k].texture, "%s", argv[i]);
            snprintf(s[k].format, sizeof s[k].format, "%s", argv[i + 1]);
            snprintf(s[k].file, sizeof s[k].file, "%s", argv[i + 2]);
        }
        dir_in = argv[5], dir_out = argv[6];
        if (!mod_assets_skin(m, n, argv[3], argv[4], s, k, rd, NULL, pt, NULL, why, sizeof why)) return printf("refused %s\n", why), 0;
        return printf("ok\n"), 0;
    }
    return 2;
}
"""


# ---- the Switch 2's block-linear layout, from the GOB's address bits (tests/test_texture_decode.py's) ----
def gob_offset(x, y, gobs, pitch):
    a = (y // (8 * gobs)) * 512 * gobs * pitch + (x // 64) * 512 * gobs + (y % (8 * gobs) // 8) * 512
    return a + (((x & 63) >> 5) << 8 | ((y & 7) >> 2) << 7 | ((x & 31) >> 4) << 6 | ((y >> 1) & 1) << 5 | (y & 1) << 4 | (x & 15))


def block_linear(data, cols, rows, bpb, gobs_log2):
    gobs = 1 << gobs_log2
    pitch = (cols * bpb + 63) // 64
    out = bytearray(pitch * 512 * gobs * ((rows + 8 * gobs - 1) // (8 * gobs)))
    for y in range(rows):
        for x in range(cols * bpb):
            out[gob_offset(x, y, gobs, pitch)] = data[y * cols * bpb + x]
    return bytes(out)


def level_bh(bh, rows):
    """NVN's lowering of a block height to a level's rows (host/nvn_layout.c adj_tile)"""
    if not bh:
        return 0
    x = 8 << (bh - 1)
    if x >= rows:
        while True:
            bh -= 1
            if not bh:
                break
            x >>= 1
            if x < rows:
                break
    return bh


# ---- images and their mip chains, worked out here ----
def to_linear(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def to_srgb(v):
    v = min(max(v, 0.0), 1.0)
    s = v * 12.92 if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
    return int(s * 255.0 + 0.5)


def halve(px, w, h, srgb):
    dw, dh = max(w // 2, 1), max(h // 2, 1)
    out = bytearray(dw * dh * 4)
    for y in range(dh):
        for x in range(dw):
            x0 = 2 * x if w > 1 else 0
            y0 = 2 * y if h > 1 else 0
            x1, y1 = (x0 + 1 if w > 1 else x0), (y0 + 1 if h > 1 else y0)
            ps = [(y0 * w + x0) * 4, (y0 * w + x1) * 4, (y1 * w + x0) * 4, (y1 * w + x1) * 4]
            for c in range(4):
                if srgb and c < 3:
                    out[(y * dw + x) * 4 + c] = to_srgb(sum(to_linear(px[p + c]) for p in ps) / 4)
                else:
                    out[(y * dw + x) * 4 + c] = (sum(px[p + c] for p in ps) + 2) // 4
    return bytes(out), dw, dh


def picture(w, h, seed):
    """an image of gradients and waves (a picture, as a skin is: BC7 is checked against it within a few steps), its alpha
    in blocks of two values"""
    rng = random.Random(seed)
    fx, fy = rng.uniform(3, 9), rng.uniform(3, 9)
    return bytes(v for y in range(h) for x in range(w) for v in (
        (x * 255 // max(w - 1, 1)) & 255, (y * 255 // max(h - 1, 1)) & 255,
        int(127.5 + 127.4 * math.sin(x / fx) * math.cos(y / fy)), 255 if (x // 3 + y // 5) % 4 else 128))


def png(w, h, px):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + px[y * w * 4:(y + 1) * w * 4] for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + \
        chunk(b"IEND", b"")


# ---- a BNTX's frame, read here on its own ----
def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def relocations(b, rlt):
    """{pointer's offset: its section} of a relocation table (nn::util's: sections, then entries of an offset, a count of
    structs, the pointers in each and the words skipped after them)"""
    check(b[rlt:rlt + 4] == b"_RLT" and u32(b, rlt + 4) == rlt, "the relocation table's head")
    ns = u32(b, rlt + 8)
    eb = rlt + 0x10 + 0x18 * ns
    out = {}
    for s in range(ns):
        ptr, off, size, ei, ec = struct.unpack_from("<QIIII", b, rlt + 0x10 + 0x18 * s)
        for e in range(ei, ei + ec):
            at, structs, offs, pad = struct.unpack_from("<IHBB", b, eb + 8 * e)
            for k in range(structs):
                for j in range(offs):
                    out[at + 8 * (k * (offs + pad) + j)] = s
    return out


def bntx_frame(b, name, fmt, w, h, levels, comp):
    """the header, the strings, the dictionary, the BRTI and the relocation table of a file the writer made"""
    check(b[:4] == b"BNTX" and u32(b, 8) == 0x00040101 and u16(b, 0xc) == 0xFEFF and b[0x20:0x24] == b"Ounc", "the header")
    check(u32(b, 0x1c) == len(b), "the header's size is the file's")
    info, brtd, dic = u64(b, 0x28), u64(b, 0x30), u64(b, 0x38)
    brti = u64(b, info)
    check(b[brti:brti + 4] == b"BRTI" and b[brtd:brtd + 4] == b"BRTD" and b[dic:dic + 4] == b"_DIC", "the blocks")
    name_at = u64(b, brti + 0x60)
    check(b[name_at + 2:name_at + 2 + u16(b, name_at)].decode() == name and u32(b, 0x10) == name_at + 2, "the name")
    check(u16(b, brti + 0x16) == levels and u32(b, brti + 0x1c) == fmt and u32(b, brti + 0x24) == w and u32(b, brti + 0x28) == h,
          "the BRTI's levels, format and size")
    check(b[brti + 0x58:brti + 0x5c] == bytes(comp) and b[brti + 0x5c] == 1, "the BRTI's channels and view")
    # the dictionary: a root (the empty string) and the key, which tests its first set bit, counted from its last byte
    key = name.encode()
    bit = next(i for i in range(len(key) * 8) if (key[len(key) - 1 - i // 8] >> (i % 8)) & 1)
    check(u32(b, dic + 8) == 0xFFFFFFFF and u16(b, dic + 12) == 1 and u16(b, dic + 14) == 0 and u16(b, u64(b, dic + 16)) == 0,
          "the dictionary's root")
    check(u32(b, dic + 24) == bit and u16(b, dic + 28) == 0 and u16(b, dic + 30) == 1 and u64(b, dic + 32) == name_at, "the dictionary's key")
    rel = relocations(b, u32(b, 0x18))
    mips = u64(b, brti + 0x70)
    want = {0x28: 0, 0x38: 0, 0x40: 0, info: 0, dic + 16: 0, dic + 32: 0, brti + 0x60: 0, brti + 0x68: 0, brti + 0x70: 0,
            brti + 0x80: 0, brti + 0x88: 0, 0x30: 1}
    for lv in range(levels):
        want[mips + 8 * lv] = 1
    check(rel == want, "the relocation table lists the file's pointers, each in its section: %s, not %s" % (
        sorted((hex(k), v) for k, v in rel.items()), sorted((hex(k), v) for k, v in want.items())))
    ns = u32(b, u32(b, 0x18) + 8)
    secs = [struct.unpack_from("<QIIII", b, u32(b, 0x18) + 0x10 + 0x18 * s) for s in range(ns)]
    check(secs[1][1] == brtd and secs[1][1] + secs[1][2] == u32(b, 0x18) and secs[0][2] == mips + 8 * levels, "the sections")
    check(u64(b, mips) == 0x1000 and u64(b, brtd + 8) == u32(b, 0x18) - brtd, "the data's place")


def bntx_checks(run, tmp):
    # (1) the layout: levels' offsets, sizes and block heights, worked out here
    for fmt, w, h, levels, bh in ((0x0B01, 300, 200, 9, 4), (0x2006, 100, 260, 9, 3), (0x2001, 4, 4, 3, 0), (0x0B06, 1, 1, 1, 0),
                                  (0x2006, 768, 768, 10, 4)):
        bw = 4 if fmt >> 8 == 0x20 else 1
        bpb = 16 if fmt >> 8 == 0x20 else 4
        lines = run("layout", "%x" % fmt, w, h, levels, bh).splitlines()
        off = 0
        for lv in range(levels):
            lw, lh = max(w >> lv, 1), max(h >> lv, 1)
            cols, rows = (lw + bw - 1) // bw, (lh + bw - 1) // bw
            b = level_bh(bh, rows)
            size = (cols * bpb + 63) // 64 * 512 * (1 << b) * ((rows + 8 * (1 << b) - 1) // (8 * (1 << b)))
            check(lines[lv] == "level %d %d %d %d" % (lv, off, size, b), "layout %x %dx%d level %d: %s" % (fmt, w, h, lv, lines[lv]))
            off += size
        check(lines[levels].startswith("total %d" % off), "layout %x %dx%d: its total" % (fmt, w, h))
    check(run("layout", "9901", 4, 4, 1, 0).strip() == "refused" and run("layout", "0b01", 0, 4, 1, 0).strip() == "refused" and
          run("layout", "0b01", 4, 4, 16, 0).strip() == "refused", "layout: an unknown format, a side of 0, 16 levels refused")
    # (2) the swizzle, against the GOB's bits
    rng = random.Random(5)
    for cols, rows, bpb, bh in ((7, 9, 4, 0), (33, 70, 4, 2), (20, 41, 16, 4), (3, 3, 16, 1), (130, 5, 4, 3)):
        data = bytes(rng.getrandbits(8) for _ in range(cols * rows * bpb))
        (tmp / "lin.bin").write_bytes(data)
        run("swizzle", cols, rows, bpb, bh, tmp / "lin.bin", tmp / "sw.bin")
        check((tmp / "sw.bin").read_bytes() == block_linear(data, cols, rows, bpb, bh), "swizzle %dx%d of %d bytes, %d GOBs" % (
            cols, rows, bpb, 1 << bh))
    print("ok: the block-linear layout: the Switch 2's GOB, levels' block heights and sizes")
    # (3) whole files of images: read back by nx2/texture_index.py and decoded level by level
    for name, fmt, w, h in (("M1a2b3c4d_Test_0", 0x0B06, 37, 21), ("M1a2b3c4d_Test_1", 0x0B01, 64, 64), ("Mx", 0x0B06, 1, 1),
                            ("M1a2b3c4d_RedCucco_12", 0x2006, 70, 46), ("M1a2b3c4d_Bc7", 0x2001, 128, 32)):
        px = picture(w, h, w * 7 + h)
        (tmp / "px.bin").write_bytes(px)
        check(run("rgba", name, "%x" % fmt, w, h, tmp / "px.bin", tmp / "t.bntx").strip() == "ok", "write %s" % name)
        b = (tmp / "t.bntx").read_bytes()
        levels = 1
        while (w >> levels) or (h >> levels):
            levels += 1
        bntx_frame(b, name, fmt, w, h, levels, (2, 3, 4, 5))
        entries = texture_index.brti_entries(b)
        check(len(entries) == 1 and entries[0][:6] == (name, fmt, w, h, levels, "2d"), "texture_index reads %s: %s" % (name, entries))
        srgb = (fmt & 0xFF) == 6
        cur, cw, ch = px, w, h
        worst = 0
        for lv in range(levels):
            out = run("decode", tmp / "t.bntx", lv, tmp / "lv.bin").split()
            check(out[0] == "ok" and int(out[3]) == cw and int(out[4]) == ch, "%s level %d decodes: %s" % (name, lv, out))
            got = (tmp / "lv.bin").read_bytes()
            if fmt >> 8 == 0x0B:
                check(got == cur, "%s level %d is the image's mip, exactly" % (name, lv))
            else:
                # (the first two levels within a few steps; the small ones, whose blocks hold the whole picture's three
                # gradients that a block's line of colours cannot, within far less than noise is: ~85)
                mean = sum(abs(a - c) for a, c in zip(got, cur)) / len(cur)
                check(mean <= (8 if lv < 2 else 48), "%s: BC7 level %d is %.1f off the image on average" % (name, lv, mean))
                worst = max(worst, mean) if lv < 2 else worst
            if lv + 1 < levels:
                cur, cw, ch = halve(cur, cw, ch, srgb)
        print("ok: %s (%x %dx%d, %d levels): read back and decoded%s" % (name, fmt, w, h, levels,
                                                                       ", BC7 %.1f off on average (its first levels)" % worst if fmt >> 8 == 0x20 else " exactly"))
    check(run("rgba", "x", "1a01", 4, 4, tmp / "px.bin", tmp / "t.bntx").startswith("refused"), "BC1 is not written")
    check(run("rgba", "", "0b01", 4, 4, tmp / "px.bin", tmp / "t.bntx").startswith("refused"), "an empty name is refused")
    # (4) a file of tiled data given whole: the frame, any format's layout, its channels
    data = bytes(rng.getrandbits(8) for _ in range(0x10000))
    for fmt, w, h, levels, bh, comp in ((0x1A01, 64, 64, 1, 2, "02030401"), (0x3406, 96, 40, 4, 0, "02030405"), (0x1E01, 32, 8, 6, 1, "02030001")):
        size = int(run("layout", "%x" % fmt, w, h, levels, bh).splitlines()[-1].split()[1])
        (tmp / "d.bin").write_bytes(data[:size])
        check(run("tiled", "Tiled_%x" % fmt, "%x" % fmt, w, h, levels, bh, comp, tmp / "d.bin", tmp / "t.bntx").strip() == "ok", "tiled %x" % fmt)
        b = (tmp / "t.bntx").read_bytes()
        bntx_frame(b, "Tiled_%x" % fmt, fmt, w, h, levels, bytes.fromhex(comp))
        check(b[0x1000:0x1000 + size] == data[:size] and u32(b, u64(b, u64(b, 0x28)) + 0x34) == bh, "tiled %x: its data and block height" % fmt)
        (tmp / "d.bin").write_bytes(data[:size - 1])
        check(run("tiled", "T", "%x" % fmt, w, h, levels, bh, comp, tmp / "d.bin", tmp / "t.bntx").startswith("refused"),
              "tiled %x: data that is not the layout's size refused" % fmt)
    print("ok: the BNTX frame: header, strings, dictionary, BRTI and relocation table")


# ---- a BFRES made here: the layout host/bfres_edit.h reads ----
class Fres:
    def __init__(self, materials, bones, room, version=0x000A0400, models=1, file_name="Test_Model.Test_Model", model="Test_Model"):
        self.b = bytearray(0x100)
        self.relocs = []   # (offset of a pointer)
        self.strings = {}
        pool_strings = [file_name, model] + [m for m, _ in materials] + bones + sorted({t for _, ts in materials for t in ts})
        struct.pack_into("<8sIHBB", self.b, 0, b"FRES    ", version, 0xFEFF, 0x0C, 0)
        fmdl = self.alloc(0x78)
        fskl = self.alloc(0x40)
        bone_at = self.alloc(0x58 * len(bones))
        mats = self.alloc(0xB0 * len(materials))
        arrays = [self.alloc(8 * len(ts)) for _, ts in materials]
        # the pool
        self.str_at = self.alloc(0x18)
        self.b[self.str_at:self.str_at + 4] = b"_STR"
        for s in pool_strings:
            if s in self.strings:
                continue
            if len(self.b) & 1:
                self.b.append(0)
            self.strings[s] = len(self.b)
            self.b += struct.pack("<H", len(s)) + s.encode() + b"\0"
        if len(self.b) & 1:
            self.b.append(0)
        self.pool_end = len(self.b)
        struct.pack_into("<I", self.b, self.str_at + 0x10, len(self.strings))
        # the header
        self.ptr(0x20, self.strings[file_name])
        struct.pack_into("<I", self.b, 0x10, self.strings[file_name] + 2)
        self.ptr(0x28, fmdl)
        self.ptr(0xD0, self.str_at + 0x14)
        struct.pack_into("<IH", self.b, 0xD8, self.pool_end - self.str_at, models)
        struct.pack_into("<H", self.b, 0x16, self.str_at)
        self.b[fmdl:fmdl + 4] = b"FMDL"
        self.ptr(fmdl + 8, self.strings[model])
        self.ptr(fmdl + 0x18, fskl)
        self.ptr(fmdl + 0x38, mats)
        struct.pack_into("<H", self.b, fmdl + 0x6C, len(materials))
        self.b[fskl:fskl + 4] = b"FSKL"
        self.ptr(fskl + 0x10, bone_at)
        struct.pack_into("<H", self.b, fskl + 0x38, len(bones))
        for i, n in enumerate(bones):
            self.ptr(bone_at + 0x58 * i, self.strings[n], group="bones")
        for i, (mname, ts) in enumerate(materials):
            m = mats + 0xB0 * i
            self.b[m:m + 4] = b"FMAT"
            self.ptr(m + 8, self.strings[mname])
            self.ptr(m + 0x20, arrays[i])
            self.b[m + 0xA2] = len(ts)
            for t, tn in enumerate(ts):
                self.ptr(arrays[i] + 8 * t, self.strings[tn], group="tex%d" % i)
        # the GPU data, room bytes after the pool, then the relocation table
        self.gpu = (self.pool_end + room + 0xFFF) & ~0xFFF if room is not None else self.pool_end
        self.b += bytes(self.gpu - len(self.b))
        rng = random.Random(len(self.b))
        self.b += bytes(rng.randrange(1, 256) for _ in range(0x1000))
        self.rlt = len(self.b)
        entries = []
        groups = {}
        for at, g in self.relocs:
            if g:
                groups.setdefault(g, []).append(at)
            else:
                entries.append(struct.pack("<IHBB", at, 1, 1, 0))
        for g, ats in groups.items():
            if g == "bones":   # (the bones' names as one entry of structs, 0x58 bytes apart: 1 pointer and 10 words skipped)
                entries.append(struct.pack("<IHBB", ats[0], len(ats), 1, 10))
            else:              # (an array of names as one entry of several pointers)
                entries.append(struct.pack("<IHBB", ats[0], 1, len(ats), 0))
        self.b += b"_RLT" + struct.pack("<III", self.rlt, 2, 0)
        self.b += struct.pack("<QIIII", 0, 0, self.pool_end, 0, len(entries))
        self.b += struct.pack("<QIIII", 0, self.gpu, 0x1000, len(entries), 0)
        self.b += b"".join(entries)
        struct.pack_into("<II", self.b, 0x18, self.rlt, len(self.b))
        struct.pack_into("<Q", self.b, self.str_at + 8, self.rlt - self.str_at)

    def alloc(self, n):
        at = (len(self.b) + 7) & ~7
        self.b += bytes(at - len(self.b) + n)
        return at

    def ptr(self, at, v, group=None):
        struct.pack_into("<Q", self.b, at, v)
        self.relocs.append((at, group))


def string_at(b, p):
    return b[p + 2:p + 2 + u16(b, p)].decode()


def fres_names(b):
    """each material's texture names, the file's name, by the pointers (read here on their own)"""
    fmdl = u64(b, 0x28)
    mats, n = u64(b, fmdl + 0x38), u16(b, fmdl + 0x6C)
    out = []
    for i in range(n):
        m = mats + 0xB0 * i
        out.append([string_at(b, u64(b, u64(b, m + 0x20) + 8 * t)) for t in range(b[m + 0xA2])])
    return out, string_at(b, u64(b, 0x20))


def bfres_checks(run, tmp):
    materials = [("Mt_Body", ["Mt_Body_Alb", "Mt_Body_Nrm", "CmnTex_Fur"]), ("Mt_Hair", ["Mt_Hair_Alb", "CmnTex_Fur", "Mt_Body_Nrm"])]
    bones = ["Root", "Spine_1", "Head", "Wing_L", "Wing_R"]
    for room, label in ((4096, "room after the pool"), (None, "no room after the pool")):
        f = Fres(materials, bones, room)
        (tmp / "m.bfres").write_bytes(bytes(f.b))
        info = run("info", tmp / "m.bfres").splitlines()
        check(info[0] == "info a0400 1 2 5 4 Test_Model Test_Model.Test_Model", "info: %s" % info[0])
        check([x.split(" ", 1)[1] for x in info if x.startswith("texture ")] == ["Mt_Body_Alb", "Mt_Body_Nrm", "CmnTex_Fur", "Mt_Hair_Alb"]
              and [x.split(" ", 1)[1] for x in info if x.startswith("bone ")] == bones, "info: the textures and bones")
        out = run("rename", tmp / "m.bfres", tmp / "r.bfres", "M1a2b3c4d_Red.Test_Model", "Mt_Body_Nrm", "M1a2b3c4d_Red_0",
                  "CmnTex_Fur", "M1a2b3c4d_Red_1").split()
        check(out[0] == "ok", "rename (%s): %s" % (label, out))
        a, b = bytes(f.b), (tmp / "r.bfres").read_bytes()
        names, file_name = fres_names(b)
        check(names == [["Mt_Body_Alb", "M1a2b3c4d_Red_0", "M1a2b3c4d_Red_1"], ["Mt_Hair_Alb", "M1a2b3c4d_Red_1", "M1a2b3c4d_Red_0"]] and
              file_name == "M1a2b3c4d_Red.Test_Model" and string_at(b, u32(b, 0x10) - 2) == file_name, "rename (%s): the names %s %s" % (
                  label, names, file_name))
        rel_a, rel_b = relocations(a, u32(a, 0x18)), relocations(b, u32(b, 0x18))
        check(rel_a == rel_b, "rename (%s): the same pointers relocated" % label)
        changed = {0x20} | {u64(a, u64(a, 0x28) + 0x38) + 0xB0 * i for i in range(2)}
        moved = []
        for at in rel_a:
            if u64(a, at) != u64(b, at):
                moved.append(at)
        tex_ptrs = {u64(a, m + 0x20) + 8 * t for m in (u64(a, u64(a, 0x28) + 0x38) + 0xB0 * i for i in range(2)) for t in range(3)}
        check(set(moved) <= tex_ptrs | {0x20}, "rename (%s): only the renamed names' pointers changed: %s" % (label, [hex(x) for x in moved]))
        check(len(b) == u32(b, 0x1c) and b[u32(b, 0x18):u32(b, 0x18) + 4] == b"_RLT", "rename (%s): the header's size and table" % label)
        if room:
            check(len(b) == len(a) and u32(b, 0x18) == u32(a, 0x18), "rename (room): the file keeps its size and its table")
            grow = u32(b, 0xD8) - u32(a, 0xD8)
            sec0 = struct.unpack_from("<QIIII", b, u32(b, 0x18) + 0x10)
            check(grow > 0 and sec0[2] == f.pool_end + grow and u32(b, f.str_at + 0x10) == u32(a, f.str_at + 0x10) + 3,
                  "rename (room): the pool's size, section and count grown over the 3 new strings")
            diff = [i for i in range(len(a)) if a[i] != b[i]]
            allowed = set()
            for at in moved + [0x10, 0xD8, f.str_at + 0x10]:
                allowed |= set(range(at, at + 8))
            allowed |= set(range(f.pool_end, f.pool_end + grow)) | set(range(u32(a, 0x18) + 0x10, u32(a, 0x18) + 0x28))
            check(all(i in allowed for i in diff), "rename (room): a byte changed that is not a pointer, the pool's or its new strings")
        else:
            check(len(b) > len(a) and u32(b, 0x18) > u32(a, 0x18), "rename (no room): the table moved after the new strings")
            allowed = {k for at in moved + [0x10, 0x18, f.str_at + 8] for k in range(at, at + 8)}
            check(all(a[i] == b[i] or i in allowed for i in range(f.pool_end)), "rename (no room): the structures as they were")
            check(u32(b, 0xD8) == u32(a, 0xD8) and u32(b, f.str_at + 0x10) == u32(a, f.str_at + 0x10),
                  "rename (no room): the pool's size and count as they were (the new strings are not in it)")
            check(b[f.gpu:f.gpu + 0x1000] == a[f.gpu:f.gpu + 0x1000], "rename (no room): the GPU data where it was")
            check(u64(b, f.str_at + 8) == u32(b, 0x18) - f.str_at, "rename (no room): the pool's block reaches the moved table")
        print("ok: a model renamed (%s): its materials' textures, its file name, nothing else" % label)
    f = Fres(materials, bones, 4096)
    (tmp / "m.bfres").write_bytes(bytes(f.b))
    check(run("rename", tmp / "m.bfres", tmp / "r.bfres", "-", "Mt_Nothing", "X").startswith("refused the model's materials name no texture"),
          "rename: a texture the materials do not name is refused")
    check(run("rename", tmp / "m.bfres", tmp / "r.bfres", "-").startswith("ok"), "rename: nothing renamed is the file again")
    check((tmp / "r.bfres").read_bytes() == bytes(f.b), "rename: nothing renamed changes no byte")
    for what, g in (("version 9", Fres(materials, bones, 64, version=0x00090000)), ("two models", Fres(materials, bones, 64, models=2))):
        (tmp / "m.bfres").write_bytes(bytes(g.b))
        check(run("info", tmp / "m.bfres").startswith("refused"), "info: %s refused" % what)
    whole = bytes(f.b)
    rng = random.Random(9)
    for cut in sorted({rng.randrange(0x40, len(whole)) for _ in range(40)} | {0x100, 0x1C0, f.pool_end}):
        b = bytearray(whole[:cut])
        struct.pack_into("<I", b, 0x1c, min(u32(b, 0x1c), len(b))) if len(b) >= 0x20 else None
        (tmp / "m.bfres").write_bytes(bytes(b))
        out = run("rename", tmp / "m.bfres", tmp / "r.bfres", "-", "Mt_Body_Alb", "X")
        check(out.startswith("refused") or out.startswith("ok"), "a cut model (%d bytes): %s" % (cut, out))
    for k in range(60):   # (bytes changed at random: refused or renamed, never past the file)
        b = bytearray(whole)
        for _ in range(4):
            b[rng.randrange(len(b))] = rng.randrange(256)
        (tmp / "m.bfres").write_bytes(bytes(b))
        run("info", tmp / "m.bfres")
        run("rename", tmp / "m.bfres", tmp / "r.bfres", "-", "Mt_Body_Alb", "X")
    print("ok: models refused: a texture not named, version 9, two models; cut and damaged files read without a crash")


def skin_checks(run, tmp):
    materials = [("Mt_Body", ["Mt_Body_Alb", "Mt_Body_Nrm", "CmnTex_Fur"]), ("Mt_Eye", ["Mt_Eye_Alb"])]
    f = Fres(materials, ["Root", "Head"], None, file_name="Animal_Test.Animal_Test", model="Animal_Test")
    inp, out = tmp / "in", tmp / "out"
    (inp / "Tex").mkdir(parents=True)
    (inp / "skins").mkdir()
    out.mkdir()
    (inp / "model.bfres").write_bytes(bytes(f.b))
    # the game's textures, made here: an sRGB colour one, a linear normal map (red, green, zero, one), none for the eye
    px = picture(16, 16, 1)
    (tmp / "px.bin").write_bytes(px)
    run("rgba", "Mt_Body_Alb", "2006", 16, 16, tmp / "px.bin", inp / "Tex/Mt_Body_Alb.bntx")
    (tmp / "d.bin").write_bytes(bytes(int(run("layout", "1e01", 16, 16, 1, 0).splitlines()[-1].split()[1])))
    run("tiled", "Mt_Body_Nrm", "1e01", 16, 16, 1, 0, "02030001", tmp / "d.bin", inp / "Tex/Mt_Body_Nrm.bntx")
    red = picture(40, 24, 2)
    (inp / "skins/0.png").write_bytes(png(40, 24, red))
    (inp / "skins/1.png").write_bytes(png(8, 8, picture(8, 8, 3)))
    (inp / "skins/2.png").write_bytes(png(20, 20, picture(20, 20, 4)))
    (inp / "skins/bad.png").write_bytes(b"\x89PNG\r\n\x1a\n not one")
    r = run("skin", inp / "model.bfres", "M1a2b3c4d_RedTest", "Animal_Test", inp, out,
            "Mt_Body_Alb", "auto", "skins/0.png", "Mt_Body_Nrm", "rgba8", "skins/1.png", "Mt_Eye_Alb", "bc7", "skins/2.png")
    check(r.splitlines()[-1] == "ok", "skin: %s" % r)
    check(r.splitlines()[:4] == ["put Tex/M1a2b3c4d_RedTest_0.bntx %d" % (out / "M1a2b3c4d_RedTest_0.bntx").stat().st_size,
                                 "put Tex/M1a2b3c4d_RedTest_1.bntx %d" % (out / "M1a2b3c4d_RedTest_1.bntx").stat().st_size,
                                 "put Tex/M1a2b3c4d_RedTest_2.bntx %d" % (out / "M1a2b3c4d_RedTest_2.bntx").stat().st_size,
                                 "put Model/M1a2b3c4d_RedTest.Animal_Test.bfres %d" % (out / "M1a2b3c4d_RedTest.Animal_Test.bfres").stat().st_size],
          "skin: the files made, by their paths: %s" % r)
    names, file_name = fres_names((out / "M1a2b3c4d_RedTest.Animal_Test.bfres").read_bytes())
    check(names == [["M1a2b3c4d_RedTest_0", "M1a2b3c4d_RedTest_1", "CmnTex_Fur"], ["M1a2b3c4d_RedTest_2"]] and
          file_name == "M1a2b3c4d_RedTest.Animal_Test", "skin: the model names the skin's textures: %s %s" % (names, file_name))
    for k, fmt, comp, size in ((0, 0x2006, "02030405", (40, 24)), (1, 0x0B01, "02030001", (8, 8)), (2, 0x2006, "02030405", (20, 20))):
        o = run("decode", out / ("M1a2b3c4d_RedTest_%d.bntx" % k), 0, tmp / "lv.bin").split()
        check(o[:5] == ["ok", "M1a2b3c4d_RedTest_%d" % k, "%x" % fmt, str(size[0]), str(size[1])] and o[7] == comp,
              "skin: texture %d is %x with channels %s: %s" % (k, fmt, comp, o))
    got = (tmp / "lv.bin").read_bytes()
    check(sum(abs(a - b) for a, b in zip(got, picture(20, 20, 4))) / len(got) <= 8, "skin: the eye's texture is its image")
    run("decode", out / "M1a2b3c4d_RedTest_1.bntx", 0, tmp / "lv.bin")
    check((tmp / "lv.bin").read_bytes() == picture(8, 8, 3), "skin: the rgba8 texture is its image exactly")
    check(run("skin", inp / "model.bfres", "M1a2b3c4d_RedTest", "Animal_Test", inp, out, "Mt_Body_Alb", "auto", "skins/bad.png")
          .startswith("refused the skin's image for Mt_Body_Alb:"), "skin: an image that is not a PNG is refused")
    check(run("skin", inp / "model.bfres", "M1a2b3c4d_RedTest", "Animal_Test", inp, out, "Mt_Body_Alb", "auto", "skins/none.png")
          .startswith("refused the skin's image for Mt_Body_Alb cannot be read"), "skin: an image that is not there is refused")
    check(run("skin", inp / "model.bfres", "M1a2b3c4d_RedTest", "Animal_Test", inp, out, "Mt_Wing_Alb", "auto", "skins/0.png")
          .startswith("refused the copied model (Animal_Test.Animal_Test): the model's materials name no texture \"Mt_Wing_Alb\""),
          "skin: a texture the model does not name is refused")
    print("ok: a skin: the copied model under the skin's project and its textures in the game textures' formats")


def model_checks(run, tmp):
    import test_mod_patch as mp      # (its made-up BYML)
    import test_mods_archives as arch   # (its made-up SARC archives)
    materials = [("Mt_Lamp", ["M1a2b3c4d_Lamp_Alb", "CmnTex_Glass"])]
    bones = ["Root", "Lamp_Base", "Head"]
    pack = arch.sarc({
        "Actor/Obj_X.engine__actor__ActorParam.bgyml": mp.byml({"Components": {"ModelBindRef": "?Component/ModelBind/X.bgyml"}}),
        "Component/ModelBind/X.engine__component__ModelBindParam.bgyml": mp.byml({"BindTargets": [{"AttachBone": "Head", "Pos": [mp.F(0.0)]}],
                                                                                  "FmdbNameForRepresentativeBone": "Obj_X"}),
        "Component/Phive/X.phive__ControllerSetParam.bgyml": mp.byml({"TrackingBoneName": "Skl_Root", "HelperBones": [
            {"BoneName": "Wing_L"}, {"BoneName": "Head"}], "BoneList": ["Lamp_Base", "Tail"], "Path": "Work/Phive/x.bgyml"}),
        "Component/Other/X.game__x.bgyml": mp.byml({"BoneName": "", "Name": "NotABone", "BaseBone": "Phys/Bone.x"}),
        "Model/readme.txt": b"no BYML",
    })
    (tmp / "pack.sarc").write_bytes(pack)
    named = [x.split(" ", 1)[1] for x in run("bones", tmp / "pack.sarc").splitlines() if x.startswith("bone ")]
    check(sorted(named) == ["Head", "Lamp_Base", "Skl_Root", "Tail", "Wing_L"], "the bones an actor's components name, each once: %s" % named)
    (tmp / "tex.txt").write_text("M1a2b3c4d_Lamp_Alb\nCmnTex_Glass\n")
    f = Fres(materials, bones, 64, file_name="M1a2b3c4d_Lamp.M1a2b3c4d_Lamp", model="M1a2b3c4d_Lamp")
    (tmp / "lamp.bfres").write_bytes(bytes(f.b))
    out = run("model", tmp / "lamp.bfres", "M1a2b3c4d_Lamp", tmp / "pack.sarc", tmp / "tex.txt").strip()
    check(out.startswith("ok [") and sorted(out[4:-1].split(", ")) == ["Skl_Root", "Tail", "Wing_L"],
          "a model of the mod's: used, the bones it lacks said: %s" % out)
    check(run("model", tmp / "lamp.bfres", "M1a2b3c4d_Lamp", "-", tmp / "tex.txt").strip() == "ok []", "a model with no pack to check")
    check(run("model", tmp / "lamp.bfres", "M1a2b3c4d_Other", "-", tmp / "tex.txt").startswith(
        "refused its model is named M1a2b3c4d_Lamp, not M1a2b3c4d_Other"), "a model whose name is not the file's is refused")
    (tmp / "tex.txt").write_text("CmnTex_Glass\n")
    check(run("model", tmp / "lamp.bfres", "M1a2b3c4d_Lamp", "-", tmp / "tex.txt").startswith(
        "refused its materials name the texture M1a2b3c4d_Lamp_Alb, which neither the mod nor the game has"),
        "a model naming a texture nobody has is refused")
    for what, g in (("version 9", Fres(materials, bones, 64, version=0x00090000, model="M1a2b3c4d_Lamp")),
                    ("two models", Fres(materials, bones, 64, models=2, model="M1a2b3c4d_Lamp")),
                    ("no bones", Fres(materials, [], 64, model="M1a2b3c4d_Lamp"))):
        (tmp / "bad.bfres").write_bytes(bytes(g.b))
        check(run("model", tmp / "bad.bfres", "M1a2b3c4d_Lamp", "-", tmp / "tex.txt").startswith("refused"), "a model of %s is refused" % what)
    (tmp / "bad.bfres").write_bytes(b"Yaz0 not a model")
    check(run("model", tmp / "bad.bfres", "M1a2b3c4d_Lamp", "-", tmp / "tex.txt").startswith("refused not a BFRES file"), "not a BFRES")
    print("ok: a model of the mod's checked: its version, its name, its textures, the bones its actor's components name")


# ---- animations: longshot-mod anim's file (assets/modding/packages/mod-tools/lib/assets.js), read here on its own ----
ANIM_JS = r"""
import fs from "node:fs";
const { readGltf, sampleGltf, writeAnimFile, resDic } = await import(process.argv[2]);
const anims = sampleGltf(readGltf(process.argv[3]), { fps: 30 });
fs.writeFileSync(process.argv[4], writeAnimFile(anims, { name: "Test_Anim", loop: true }));
fs.writeFileSync(process.argv[5], JSON.stringify(resDic(JSON.parse(process.argv[6]))));
"""


def gltf_file(path, anims):
    """a glTF of nodes Root, Head and Wing_L, each animation {name: [(node, path, interpolation, times, values)]}"""
    blob, views, accs = bytearray(), [], []

    def acc(vals, kind):
        at = len(blob)
        for v in vals:
            blob.extend(struct.pack("<%df" % len(v), *v))
        views.append({"buffer": 0, "byteOffset": at, "byteLength": len(blob) - at})
        accs.append({"bufferView": len(views) - 1, "componentType": 5126, "count": len(vals), "type": kind})
        return len(accs) - 1
    animations = []
    for name, chans in anims.items():
        samplers, channels = [], []
        for node, pth, interp, times, values in chans:
            samplers.append({"input": acc([[t] for t in times], "SCALAR"), "output": acc(values, "VEC4" if pth == "rotation" else "VEC3"),
                             "interpolation": interp})
            channels.append({"sampler": len(samplers) - 1, "target": {"node": ["Root", "Head", "Wing_L"].index(node), "path": pth}})
        animations.append({"name": name, "samplers": samplers, "channels": channels})
    import base64
    json_ = {"asset": {"version": "2.0"}, "nodes": [{"name": "Root", "children": [1, 2]}, {"name": "Head"}, {"name": "Wing_L"}],
             "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(blob)).decode()}],
             "bufferViews": views, "accessors": accs, "animations": animations}
    import json as _json
    path.write_text(_json.dumps(json_), encoding="utf-8")


def anim_checks(run, tmp):
    import json as _json
    import shutil
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: longshot-mod anim's file was not made or read")
        return
    half = math.sqrt(0.5)
    gltf_file(tmp / "a.gltf", {
        "Wait": [("Head", "translation", "LINEAR", [0, 1], [[0, 1, 0], [0, 3, 0]]),
                 ("Head", "rotation", "LINEAR", [0, 1], [[0, 0, 0, 1], [0, half, 0, half]]),
                 ("Wing_L", "scale", "STEP", [0, 0.5], [[1, 1, 1], [2, 2, 2]])],
        "Dance": [("Root", "translation", "LINEAR", [0, 0.1], [[5, 0, 0], [5, 0, 0]])],
    })
    (tmp / "anim.mjs").write_text(ANIM_JS, encoding="utf-8")
    names = ["Wait", "Dance", "Wait_Random_A", "Move_Run", "a", "Z"]
    r = subprocess.run([node, str(tmp / "anim.mjs"), str(ROOT / "assets/modding/packages/mod-tools/lib/assets.js"), str(tmp / "a.gltf"),
                        str(tmp / "a.anim.bfres"), str(tmp / "dic.json"), _json.dumps(names)], capture_output=True, text=True, timeout=120)
    check(r.returncode == 0, "longshot-mod anim's writer: %s" % r.stderr[-2000:])
    # (1) the dictionary: a radix tree whose every name is found by the game's search
    nodes = _json.loads((tmp / "dic.json").read_text())

    def bit(key, i):
        at = len(key) - 1 - (i >> 3)
        return 0 if at < 0 else (key[at] >> (i & 7)) & 1
    for k, nm in enumerate(names):
        key = nm.encode()
        prev, cur = 0, nodes[0]["left"]
        while nodes[cur]["ref"] > nodes[prev]["ref"]:
            prev, cur = cur, nodes[cur]["right"] if bit(key, nodes[cur]["ref"]) else nodes[cur]["left"]
        check(cur == k + 1, "the dictionary finds %s at node %d, not %d" % (nm, cur, k + 1))
    # (2) the file, read here: header, animations, bones, base values, curves, dictionary, relocations
    b = (tmp / "a.anim.bfres").read_bytes()
    check(b[:8] == b"FRES    " and u32(b, 8) == 0x000a0400 and u16(b, 0xdc) == 0 and u16(b, 0xe2) == 2 and u32(b, 0x1c) == len(b),
          "the animation file's header")
    check(string_at(b, u64(b, 0x20)) == "Test_Anim" and string_at(b, u32(b, 0x10) - 2) == "Test_Anim", "its name")
    rel = relocations(b, u32(b, 0x18))
    for at in rel:
        check(u64(b, at) < u32(b, 0x18), "a pointer past the file (at %x)" % at)
    arr = u64(b, 0x58)
    got = {}
    for i in range(2):
        a = arr + 0x50 * i
        check(b[a:a + 4] == b"FSKA" and u32(b, a + 4) == 0x2204, "animation %d's flags: quaternions, looping" % i)
        nm, frames, nb = string_at(b, u64(b, a + 8)), u32(b, a + 0x40), u16(b, a + 0x4c)
        check(all(u16(b, u64(b, a + 0x20) + 2 * j) == 0xFFFF for j in range(nb)), "%s's bones bound by name" % nm)
        bones = {}
        total = 0
        for j in range(nb):
            bo = u64(b, a + 0x28) + 0x38 * j
            bf = u32(b, bo + 0x28)
            nbase = 3 * bool(bf & 8) + 4 * bool(bf & 0x10) + 3 * bool(bf & 0x20)
            base = struct.unpack_from("<%df" % nbase, b, u64(b, bo + 0x10))
            cc = b[bo + 0x2e]
            check(b[bo + 0x2c:bo + 0x30] == bytes([3, 4, cc, 3 * bool(bf & 8) + 4 * bool(bf & 0x10)]) and u32(b, bo + 0x30) == total,
                  "a bone's curve places and its base values' (packed: those it gives)")
            total += cc
            curves = {}
            for k in range(cc):
                c = u64(b, bo + 8) + 0x30 * k
                fl, nk, off = u16(b, c + 0x10), u16(b, c + 0x12), u32(b, c + 0x14)
                fr = [struct.unpack_from("<h", b, u64(b, c) + 2 * f)[0] / 32 for f in range(nk)]
                width = 4 if fl & 0x80 else 2
                keys = [struct.unpack_from("<%df" % width, b, u64(b, c + 8) + 4 * width * f) for f in range(nk)]
                check(fl in (0x4001, 0x4081) and fr == list(range(nk)) and struct.unpack_from("<f", b, c + 0x1c)[0] == frames,
                      "a curve's flags and frames")
                curves[off] = keys
            bones[string_at(b, u64(b, bo))] = (u32(b, bo + 0x28), base, curves)
        check(total == u32(b, a + 0x44), "%s's curve count" % nm)
        got[nm] = (frames, bones)
    frames, bones = got["Wait"]
    check(frames == 30 and sorted(bones) == ["Head", "Wing_L"], "Wait: 30 frames of Head and Wing_L")
    flags, base, curves = bones["Head"]
    check(sorted(curves) == [0x10 + 4 * 1, 0x20] and flags & 0xF038 == 0x30 | 1 << 12 | 1 << 14, "Head: rotation and translation y move: %x %s" % (flags, sorted(curves)))
    ty = curves[0x14]
    check(abs(ty[0][0] - 1) < 1e-6 and abs(ty[15][0] - 2) < 1e-5 and abs(ty[30][0] - 3) < 1e-5 and abs(ty[15][1] - 2 / 30) < 1e-5,
          "Head's translation y: 1 to 3, its slope a frame: %s" % (ty[:2],))
    q15 = curves[0x20][15]
    check(abs(q15[1] - math.sin(math.pi / 8)) < 1e-5 and abs(q15[3] - math.cos(math.pi / 8)) < 1e-5, "Head's rotation halfway: %s" % (q15,))
    check(len(base) == 7 and abs(base[3] - 1) < 1e-6 and abs(base[4]) < 1e-6 and abs(base[5] - 1) < 1e-6,
          "Head's base values at frame 0, its rotation and translation: %s" % (base,))
    flags, base, curves = bones["Wing_L"]
    check(sorted(curves) == [4, 8, 12] and curves[4][14][0] == 1 and curves[4][15][0] == 2 and flags & 0x38 == 8 and base == (1, 1, 1),
          "Wing_L's scale steps at 0.5 s, its scale alone in its base values")
    frames, bones = got["Dance"]
    check(frames == 3 and bones["Root"][2] == {} and bones["Root"][0] & (1 << 27) == 0 and bones["Root"][1] == (5, 0, 0),
          "Dance: Root still, its translation in its base values alone")
    # (3) host/mod_assets.c's check of it, against a model
    f = Fres([("Mt", ["T"])], ["Root", "Head"], 64)
    (tmp / "m.bfres").write_bytes(bytes(f.b))
    out = run("anim", tmp / "a.anim.bfres", tmp / "m.bfres").strip()
    check(out == "ok 2 [Wait, Dance] [Wing_L]", "the animation file checked against a model: %s" % out)
    check(run("anim", tmp / "a.anim.bfres", "-").strip() == "ok 2 [Wait, Dance] []", "the animation file with no model")
    check(run("anim", tmp / "m.bfres", "-").startswith("refused a BFRES with a model in it"), "a model is no animation file")
    whole = bytes(b)
    rng = random.Random(3)
    for k in range(60):
        cut = bytearray(whole[:rng.randrange(0x40, len(whole))]) if k < 20 else bytearray(whole)
        for _ in range(0 if k < 20 else 6):
            cut[rng.randrange(len(cut))] = rng.randrange(256)
        (tmp / "x.bfres").write_bytes(bytes(cut))
        run("anim", tmp / "x.bfres", tmp / "m.bfres")
    print("ok: animations: a glTF's written as the game's animation file (curves, base values, dictionary, relocations), checked")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--cxx", default="clang++")   # (gpu/render/rx_nvn.h, which the decoder's header includes, is clang's C++)
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-assets-") as tmp:
        tmp = Path(tmp)
        (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")
        cflags = [a.cc, "-std=gnu11", "-O2", "-I", str(ROOT / "host")]
        objs = []
        for src in ("host/bntx_write.c", "host/bfres_edit.c", "host/mod_assets.c"):
            objs.append(tmp / (Path(src).stem + ".o"))
            subprocess.run([*cflags, "-Wall", "-Wextra", "-Werror", "-c", str(ROOT / src), "-o", str(objs[-1])], check=True)
        for src, extra in (("host/byml.c", []), ("host/restbl.c", []), ("host/png_decode.c", ["-I", str(ROOT / "third_party/miniz"), *MINIZ_FLAGS]),
                           ("third_party/miniz/miniz.c", MINIZ_FLAGS), ("third_party/bc7enc/bc7enc.c", [])):
            objs.append(tmp / (Path(src).stem + ".o"))
            subprocess.run([*cflags, "-w", *extra, "-c", str(ROOT / src), "-o", str(objs[-1])], check=True)
        objs.append(tmp / "harness.o")
        subprocess.run([*cflags, "-Wall", "-c", str(tmp / "harness.c"), "-o", str(objs[-1])], check=True)
        xflags = [a.cxx, "-std=c++2b", "-O2", "-DMKWVK_BUILDING", "-I", str(ROOT / "gpu" / "vk"), "-I", str(ROOT / "gpu" / "compat"),
                  "-isystem", str(SUYU)]
        for src in (SUYU / "video_core/textures/decoders.cpp", SUYU / "video_core/textures/astc.cpp", ROOT / "gpu/vk/texture_decode.cpp"):
            objs.append(tmp / (src.stem + ".o"))
            subprocess.run([*xflags, "-w", "-c", str(src), "-o", str(objs[-1])], check=True)
        exe = tmp / "assets"
        subprocess.run([*xflags, *map(str, objs), "-o", str(exe), "-lpthread", "-lm"], check=True)

        def run(*args):
            r = subprocess.run([str(exe), *map(str, args)], capture_output=True, encoding="utf-8", errors="replace", timeout=120)
            if r.returncode:
                fail("the harness stopped with %d for %s: %s" % (r.returncode, " ".join(map(str, args))[:200], r.stderr))
            return r.stdout

        bntx_checks(run, tmp)
        bfres_checks(run, tmp)
        skin_checks(run, tmp)
        model_checks(run, tmp)
        anim_checks(run, tmp)
    print("PASS: BNTX files of the mods' images, models renamed, skins made, models checked, animations written and checked")


if __name__ == "__main__":
    main()
