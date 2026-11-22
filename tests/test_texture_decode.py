"""The renderer's CPU texture decoder (gpu/vk/texture_decode.cpp mkwvk_texture_decode): level 0 of a texture of the game's
BNTX files, in the Switch 2's block-linear layout, made RGBA8 for an upscale recipe's job (host/texture_packs.c,
assets/modding/docs/textures.md#upscale-recipes). Built with suyu's unswizzle and ASTC decoder and bcdec, as the back end is, and
given textures made here, in the layout made here from the GOB's address bits (nx2/prompt_assets.py gob_offset, written
again below: not suyu's code), each block a known picture:

- BC1 (four colours from two), BC3 (BC1's colour and an alpha block), BC4 (grey), BC5 (red and green), BC7 (mode 6, its 16
  weights between black and white), ASTC 4x4, 8x8 and 12x12 (void-extent blocks, a colour each), and plain R8, R8G8,
  R8G8B8A8 and B8G8R8A8, each with a pattern that differs from block to block and within a block, so a block or a pixel
  in the wrong place is seen;
- sizes that are not a whole number of blocks (the last row and column cut) and blocks of 1 to 16 GOBs (block_height_log2
  0 to 4), several GOBs across;
- the values as stored: an sRGB format's bytes are not converted;
- what it does not take: float, signed and 16-bit formats (0), and data shorter than the level or a size past 16384 (-1).

No game data: every texture is made here.

    python -I tests/test_texture_decode.py [--cxx g++]
"""
import argparse
import random
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
SUYU = ROOT / "gpu" / "third_party" / "suyu"

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
extern "C" int mkwvk_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2,
                                    const void* data, uint64_t size, uint8_t* rgba);
int main(int argc, char** argv) {   // <format hex> <width> <height> <gobs log2> <data file> <out file>: prints the result
    if (argc != 7) return 2;
    const uint32_t f = (uint32_t)strtoul(argv[1], nullptr, 16), w = (uint32_t)atoi(argv[2]), h = (uint32_t)atoi(argv[3]),
                   g = (uint32_t)atoi(argv[4]);
    FILE* in = fopen(argv[5], "rb");
    if (!in) return 2;
    std::vector<uint8_t> d;
    for (int c; (c = fgetc(in)) != EOF;) d.push_back((uint8_t)c);
    fclose(in);
    std::vector<uint8_t> out((size_t)(w ? w : 1) * (h ? h : 1) * 4 + 1, 0xEE);
    const int r = mkwvk_texture_decode(f, w, h, g, d.data(), d.size(), out.data());
    if (out.back() != 0xEE) return 3;   // (a byte past width x height x 4 written)
    FILE* o = fopen(argv[6], "wb");
    if (!o) return 2;
    fwrite(out.data(), 1, out.size() - 1, o);
    fclose(o);
    printf("%d\n", r);
    return 0;
}
"""


def fail(what):
    raise SystemExit("FAIL: " + what)


# ---- the Switch 2's block-linear layout, from the GOB's address bits ----

def gob_offset(x, y, gobs, pitch):
    """A byte's place (x in bytes across a row of blocks, y in rows of blocks): a block of `gobs` GOBs down (64 bytes x 8
    rows each), pitch GOBs across; inside a GOB the Tegra X1's address bits with bits 5 and 6 swapped (the Switch 2's)"""
    a = (y // (8 * gobs)) * 512 * gobs * pitch + (x // 64) * 512 * gobs + (y % (8 * gobs) // 8) * 512
    return a + (((x & 63) >> 5) << 8 | ((y & 7) >> 2) << 7 | ((x & 31) >> 4) << 6 | ((y >> 1) & 1) << 5 | (y & 1) << 4 | (x & 15))


def block_linear(blocks, cols, rows, bpb, gobs_log2):
    """blocks[row][col] (bpb bytes each) laid out block-linear, padded to whole blocks of GOBs as the files are"""
    gobs = 1 << gobs_log2
    pitch = (cols * bpb + 63) // 64
    size = pitch * 512 * gobs * ((rows + 8 * gobs - 1) // (8 * gobs))
    out = bytearray(size)
    for y in range(rows):
        for x in range(cols):
            b = blocks[y][x]
            for i in range(bpb):
                out[gob_offset(x * bpb + i, y, gobs, pitch)] = b[i]
    return bytes(out)


# ---- blocks with known pictures ----

def rgb565(r, g, b):
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


RED, BLUE = (255, 0, 0), (0, 0, 255)
BC1_COLOURS = [RED, BLUE, (170, 0, 85), (85, 0, 170)]   # (colour 0 > colour 1: 2/3 and 1/3 between, exact for 0 and 255)


def bc1_block(code):
    """Red and blue, pixel i taking the colour (i + code) % 4: the block and its pixels"""
    idx = 0
    for i in range(16):
        idx |= ((i + code) % 4) << (2 * i)
    block = struct.pack("<HHI", rgb565(*RED), rgb565(*BLUE), idx)
    return block, [BC1_COLOURS[(i + code) % 4] + (255,) for i in range(16)]


def bc4_values(code):
    """A BC4 block of 255 and 0 (indices 0 and 1), pixel i 255 when (i + code) is even"""
    idx = 0
    for i in range(16):
        idx |= ((i + code) % 2) << (3 * i)
    return bytes([255, 0]) + idx.to_bytes(6, "little"), [255 if (i + code) % 2 == 0 else 0 for i in range(16)]


def bc3_block(code):
    alpha, a = bc4_values(code)
    colour, px = bc1_block(code + 1)
    return alpha + colour, [p[:3] + (a[i],) for i, p in enumerate(px)]


def bc4_block(code):
    block, v = bc4_values(code)
    return block, [(x, x, x, 255) for x in v]


def bc5_block(code):
    r, rv = bc4_values(code)
    g, gv = bc4_values(code + 1)
    return r + g, [(rv[i], gv[i], 0, 255) for i in range(16)]


BC7_WEIGHTS = [0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64]


def bc7_block(code):
    """Mode 6 from black (0, its p bit 0) to white (127, p bit 1: 255) in all four channels, pixel i weight (i + code) % 16
    (pixel 0's index has 3 bits: under 8)"""
    bits, at = 0, 0

    def put(v, n):
        nonlocal bits, at
        bits |= v << at
        at += n
    put(1 << 6, 7)   # (mode 6)
    for _ in range(4):
        put(0, 7), put(127, 7)
    put(0, 1), put(1, 1)
    idx = [(i + code) % 16 for i in range(16)]
    idx[0] %= 8
    put(idx[0], 3)
    for i in range(1, 16):
        put(idx[i], 4)
    assert at == 128
    v = [((64 - BC7_WEIGHTS[i]) * 0 + BC7_WEIGHTS[i] * 255 + 32) >> 6 for i in idx]
    return bits.to_bytes(16, "little"), [(x, x, x, x) for x in v]


def astc_block(code, bw, bh):
    """A void-extent block (one colour all over, LDR): its colour from code"""
    c = ((code * 37) % 256, (code * 91 + 7) % 256, (code * 13 + 200) % 256, 255 - code % 200)
    block = struct.pack("<Q", 0xFFFFFFFFFFFFFDFC) + struct.pack("<4H", *(x * 257 for x in c))
    return block, [c] * (bw * bh)


def plain_block(bpb, bgra):
    def make(code):
        raw = bytes(((code * 7 + k * 53) & 0xFF) for k in range(bpb))
        if bpb == 1:
            px = (raw[0], raw[0], raw[0], 255)
        elif bpb == 2:
            px = (raw[0], raw[1], 0, 255)
        elif bgra:
            px = (raw[2], raw[1], raw[0], raw[3])
        else:
            px = tuple(raw)
        return raw, [px]
    return make


def texture(make, bw, bh, w, h):
    """blocks[row][col] and the picture, w x h RGBA rows: each block made with its own code"""
    cols, rows = (w + bw - 1) // bw, (h + bh - 1) // bh
    blocks, pic = [], [[None] * w for _ in range(h)]
    for by in range(rows):
        line = []
        for bx in range(cols):
            block, px = make((by * 131 + bx * 17) % 251)
            line.append(block)
            for j in range(bh):
                for i in range(bw):
                    x, y = bx * bw + i, by * bh + j
                    if x < w and y < h:
                        pic[y][x] = px[j * bw + i]
        blocks.append(line)
    return blocks, bytes(v for row in pic for p in row for v in p)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="texture-decode-") as tmp:
        tmp = Path(tmp)
        (tmp / "harness.cpp").write_text(HARNESS, encoding="utf-8")
        flags = [a.cxx, "-std=c++2b", "-O2", "-DMKWVK_BUILDING", "-I", str(ROOT / "gpu" / "vk"), "-I", str(ROOT / "gpu" / "compat"),
                 "-isystem", str(SUYU)]
        objs = []
        for src in (SUYU / "video_core/textures/decoders.cpp", SUYU / "video_core/textures/astc.cpp"):
            objs.append(tmp / (src.stem + ".o"))
            subprocess.run([*flags, "-w", "-c", str(src), "-o", str(objs[-1])], check=True)
        objs.append(tmp / "texture_decode.o")
        subprocess.run([*flags, "-Wall", "-Wextra", "-Werror", "-c", str(ROOT / "gpu/vk/texture_decode.cpp"), "-o",
                        str(objs[-1])], check=True)
        exe = tmp / "decode"
        subprocess.run([*flags, str(tmp / "harness.cpp"), *map(str, objs), "-o", str(exe), "-lpthread"], check=True)

        def decode(fmt, w, h, gobs, data):
            (tmp / "in.bin").write_bytes(data)
            r = subprocess.run([str(exe), "%x" % fmt, str(w), str(h), str(gobs), str(tmp / "in.bin"), str(tmp / "out.bin")],
                               capture_output=True, text=True, timeout=60)
            if r.returncode:
                fail("the harness stopped with %d for format %x %dx%d: %s" % (r.returncode, fmt, w, h, r.stderr))
            return int(r.stdout), (tmp / "out.bin").read_bytes()

        cases = [  # (what, format, block w, h, bytes a block, its maker, sizes and GOBs log2)
            ("BC1", 0x1A01, 4, 4, 8, bc1_block, [(20, 12, 0), (300, 200, 4), (64, 64, 2)]),
            ("BC1 sRGB", 0x1A06, 4, 4, 8, bc1_block, [(36, 20, 1)]),
            ("BC3", 0x1C06, 4, 4, 16, bc3_block, [(20, 12, 0), (130, 300, 3)]),
            ("BC4", 0x1D01, 4, 4, 8, bc4_block, [(18, 30, 1), (512, 64, 4)]),
            ("BC5", 0x1E01, 4, 4, 16, bc5_block, [(40, 40, 2)]),
            ("BC7", 0x2006, 4, 4, 16, bc7_block, [(20, 12, 0), (100, 260, 4)]),
            ("ASTC 4x4", 0x2D06, 4, 4, 16, lambda c: astc_block(c, 4, 4), [(22, 14, 0), (200, 150, 3)]),
            ("ASTC 8x8", 0x3401, 8, 8, 16, lambda c: astc_block(c, 8, 8), [(30, 17, 1), (500, 260, 4)]),
            ("ASTC 12x12", 0x3A06, 12, 12, 16, lambda c: astc_block(c, 12, 12), [(64, 8, 0)]),
            ("R8", 0x0201, 1, 1, 1, plain_block(1, False), [(70, 90, 2)]),
            ("R8G8", 0x0901, 1, 1, 2, plain_block(2, False), [(33, 17, 0)]),
            ("R8G8B8A8", 0x0B01, 1, 1, 4, plain_block(4, False), [(70, 90, 2), (5, 3, 0)]),
            ("B8G8R8A8", 0x0C06, 1, 1, 4, plain_block(4, True), [(48, 40, 1)]),
        ]
        for what, fmt, bw, bh, bpb, make, sizes in cases:
            for w, h, gobs in sizes:
                blocks, want = texture(make, bw, bh, w, h)
                data = block_linear(blocks, len(blocks[0]), len(blocks), bpb, gobs)
                r, got = decode(fmt, w, h, gobs, data)
                if r != 1:
                    fail("%s %dx%d (blocks of %d GOBs): %d, not decoded" % (what, w, h, 1 << gobs, r))
                if got != want:
                    at = next(i for i in range(len(want)) if got[i] != want[i]) // 4
                    fail("%s %dx%d (blocks of %d GOBs): pixel (%d, %d) is %s, not %s" % (
                        what, w, h, 1 << gobs, at % w, at // w, tuple(got[at * 4:at * 4 + 4]), tuple(want[at * 4:at * 4 + 4])))
                if data and decode(fmt, w, h, gobs, data[:-1])[0] != -1:
                    fail("%s %dx%d: data shorter than the level is refused" % (what, w, h))
            print("%s: ok" % what)
        rng = random.Random(3)
        noise = bytes(rng.getrandbits(8) for _ in range(1 << 16))
        for fmt, what in ((0x1505, "R16G16B16A16 float"), (0x1D02, "BC4 signed"), (0x1E02, "BC5 signed"), (0x1F05, "BC6H"),
                          (0x0A01, "R16"), (0x2D05, "ASTC float"), (0x0B03, "R8G8B8A8 integer"), (0x9901, "no such format")):
            if decode(fmt, 16, 16, 0, noise)[0] != 0:
                fail("%s (%x) is not taken" % (what, fmt))
        for w, h in ((0, 16), (16, 0), (16385, 4), (4, 16385)):
            if decode(0x0B01, w, h, 0, noise)[0] != -1:
                fail("a size of %dx%d is refused" % (w, h))
        if decode(0x0B01, 4, 4, 6, noise)[0] != -1:
            fail("blocks of 64 GOBs are refused")
    print("texture decode: ok")


if __name__ == "__main__":
    main()
