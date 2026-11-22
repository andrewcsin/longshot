"""host/png_decode.c, the decoder of texture packs' images (a mod's own PNG, untrusted): every colour type and bit depth the
standard has, each row filter, tRNS, IDAT split over chunks and ancillary chunks skipped, against pixels made here; then
malformed files, each refused with a reason (not a PNG, cut short, a wrong CRC, no IEND, no IHDR first, a side of 0 or past
the cap, interlaced, a colour type and depth that do not go together, image data that inflates to more or less than the
image, a broken zlib stream, an unknown filter, a palette index past the palette, an unknown critical chunk, a length past
the file); then a few hundred random corruptions of good files, which must each decode or be refused, never crash. Built
with AddressSanitizer and UBSan where the compiler has them. Every file is made by this test: no game data.

    python -I tests/test_png_decode.py [--cc gcc]
"""
import argparse
import os
import random
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
               "-DMINIZ_NO_TIME"]


def build(cc, out):
    exe = out / ("png_decode_test" + (".exe" if os.name == "nt" else ""))
    base = [cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Werror=implicit-function-declaration", "-I", str(ROOT / "host"),
            "-I", str(ROOT / "third_party/miniz"), *MINIZ_FLAGS, str(ROOT / "tests/png_decode_test.c"),
            str(ROOT / "host/png_decode.c"), str(ROOT / "third_party/miniz/miniz.c"), "-o", str(exe)]
    sanitized = subprocess.run(base[:1] + ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"] + base[1:],
                               capture_output=True)
    if sanitized.returncode:
        subprocess.run(base, check=True)
    return exe


def chunk(kind, data, crc=None):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) if crc is None else crc)


def ihdr(w, h, depth, ctype, interlace=0, comp=0):
    return chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, ctype, comp, 0, interlace))


SIG = b"\x89PNG\r\n\x1a\n"
CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}


def pack_row(samples, depth):
    """samples (ints) packed at depth bits, big-endian, as a PNG row (without its filter byte)"""
    if depth == 16:
        return b"".join(struct.pack(">H", s) for s in samples)
    if depth == 8:
        return bytes(samples)
    out, acc, bits = bytearray(), 0, 0
    for s in samples:
        acc, bits = acc << depth | s, bits + depth
        if bits == 8:
            out.append(acc)
            acc, bits = 0, 0
    if bits:
        out.append(acc << (8 - bits))
    return bytes(out)


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    return a if pa <= pb and pa <= pc else b if pb <= pc else c


def filtered(rows, bpp, filters):
    """each row with its filter byte, filtered as the encoder would"""
    out, prev = [], bytes(len(rows[0]))
    for y, row in enumerate(rows):
        f = filters[y % len(filters)]
        enc = bytearray()
        for i, x in enumerate(row):
            a = row[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            pred = [0, a, b, (a + b) >> 1, paeth(a, b, c)][f]
            enc.append((x - pred) & 0xFF)
        out.append(bytes([f]) + bytes(enc))
        prev = row
    return b"".join(out)


def image(w, h, depth, ctype, rng, filters=(0,), palette=None, trns=None, key=None, split=1, extra=b""):
    """(png bytes, the RGBA8 pixels png_decode_rgba must give)"""
    ch = CHANNELS[ctype]
    maxv = (1 << depth) - 1
    rows, rgba = [], bytearray()
    for _ in range(h):
        samples = []
        for _ in range(w):
            if ctype == 3:
                px = [rng.randrange(len(palette))]
            elif key is not None and rng.random() < 0.3:
                px = list(key)
            else:
                px = [rng.randrange(maxv + 1) for _ in range(ch)]
            samples += px
            v = [s >> 8 if depth == 16 else s if depth == 8 else s * 255 // maxv for s in px]
            if ctype == 3:
                r, g, b = palette[px[0]]
                a = trns[px[0]] if trns and px[0] < len(trns) else 255
                rgba += bytes([r, g, b, a])
            elif ctype == 0:
                rgba += bytes([v[0]] * 3 + [0 if key is not None and px[0] == key[0] else 255])
            elif ctype == 2:
                rgba += bytes(v + [0 if key is not None and px == list(key) else 255])
            elif ctype == 4:
                rgba += bytes([v[0]] * 3 + [v[1]])
            else:
                rgba += bytes(v)
        rows.append(pack_row(samples, depth))
    bpp = max(1, ch * depth // 8)
    z = zlib.compress(filtered(rows, bpp, filters))
    parts = [z[i * len(z) // split:(i + 1) * len(z) // split] for i in range(split)]
    data = SIG + ihdr(w, h, depth, ctype) + extra
    if palette:
        data += chunk(b"PLTE", b"".join(bytes(c) for c in palette))
    if trns is not None:
        data += chunk(b"tRNS", bytes(trns))
    if key is not None:
        data += chunk(b"tRNS", b"".join(struct.pack(">H", k) for k in key))
    data += b"".join(chunk(b"IDAT", p) for p in parts) + chunk(b"tEXt", b"Comment\0made by a test") + chunk(b"IEND", b"")
    return data, bytes(rgba)


def run(exe, tmp, data, max_side=64):
    f, o = tmp / "in.png", tmp / "out.rgba"
    f.write_bytes(data)
    if o.exists():
        o.unlink()
    r = subprocess.run([str(exe), str(f), str(max_side), str(o)], capture_output=True, timeout=60)
    if r.returncode:
        raise SystemExit("FAIL: the decoder stopped with %d on a %d-byte file:\n%r%r" % (r.returncode, len(data), r.stdout, r.stderr))
    if not r.stdout.isascii():   # (a refusal's reason goes to the host's log and the Mods tab: never a damaged file's bytes)
        raise SystemExit("FAIL: a refusal's reason is not plain text: %r" % r.stdout)
    out = r.stdout.decode("ascii").strip()
    return out, (o.read_bytes() if out.startswith("ok") else None)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    rng = random.Random(1)
    with tempfile.TemporaryDirectory(prefix="png-decode-") as tmp:
        tmp = Path(tmp)
        exe = build(a.cc, tmp)
        good = []
        pal = [(rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(16)]
        cases = [
            ("RGBA 8, every filter", dict(w=5, h=7, depth=8, ctype=6, filters=(0, 1, 2, 3, 4))),
            ("RGBA 16", dict(w=3, h=4, depth=16, ctype=6, filters=(4, 3))),
            ("RGB 8 with a colour key", dict(w=6, h=3, depth=8, ctype=2, key=(10, 20, 30), filters=(1, 2))),
            ("RGB 16", dict(w=4, h=4, depth=16, ctype=2, filters=(2,))),
            ("grey 1", dict(w=13, h=3, depth=1, ctype=0, filters=(0, 1))),
            ("grey 2", dict(w=7, h=3, depth=2, ctype=0, filters=(3,))),
            ("grey 4 with a key", dict(w=5, h=4, depth=4, ctype=0, key=(9,), filters=(4,))),
            ("grey 8", dict(w=9, h=2, depth=8, ctype=0)),
            ("grey 16", dict(w=3, h=3, depth=16, ctype=0, filters=(1, 4))),
            ("grey and alpha 8", dict(w=4, h=5, depth=8, ctype=4, filters=(2, 3))),
            ("grey and alpha 16", dict(w=2, h=2, depth=16, ctype=4)),
            ("palette 1", dict(w=11, h=2, depth=1, ctype=3, palette=pal[:2], trns=[0])),
            ("palette 2", dict(w=6, h=3, depth=2, ctype=3, palette=pal[:4])),
            ("palette 4, alpha for some", dict(w=5, h=5, depth=4, ctype=3, palette=pal, trns=[0, 128, 255, 7], filters=(4,))),
            ("palette 8", dict(w=8, h=2, depth=8, ctype=3, palette=pal, split=3)),
            ("IDAT in five chunks", dict(w=16, h=16, depth=8, ctype=6, split=5)),
            ("a 64 x 1 strip at the cap", dict(w=64, h=1, depth=8, ctype=6)),
            ("one pixel", dict(w=1, h=1, depth=8, ctype=6)),
        ]
        for name, kw in cases:
            data, want = image(rng=rng, **kw)
            out, px = run(exe, tmp, data)
            if out != "ok %d %d" % (kw["w"], kw["h"]) or px != want:
                raise SystemExit("FAIL: %s: %s%s" % (name, out, "" if out.startswith("refused") else " (other pixels)"))
            good.append(data)

        base, _ = image(w=4, h=4, depth=8, ctype=6, rng=rng)
        z = zlib.compress(filtered([bytes(16)] * 4, 4, (0,)))

        def png(*chunks):
            return SIG + b"".join(chunks)

        idat, iend = chunk(b"IDAT", z), chunk(b"IEND", b"")
        bad_adler = z[:-1] + bytes([z[-1] ^ 1])
        refused = [
            ("not a PNG", b"GIF89a" + bytes(40)),
            ("an empty file", b""),
            ("the signature alone", SIG),
            ("cut short in a chunk", base[:len(base) - 20]),
            ("a wrong CRC", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", z, crc=0x12345678), iend)),
            ("no IEND", png(ihdr(4, 4, 8, 6), idat)),
            ("no IHDR first", png(idat, ihdr(4, 4, 8, 6), iend)),
            ("two IHDR", png(ihdr(4, 4, 8, 6), ihdr(4, 4, 8, 6), idat, iend)),
            ("an IHDR of the wrong length", png(chunk(b"IHDR", bytes(12)), idat, iend)),
            ("no image data", png(ihdr(4, 4, 8, 6), iend)),
            ("a width of 0", png(ihdr(0, 4, 8, 6), idat, iend)),
            ("a height past the cap", png(ihdr(4, 65, 8, 6), idat, iend)),
            ("a height of 2^20", png(ihdr(4, 1 << 20, 8, 6), idat, iend)),
            ("interlaced", png(ihdr(4, 4, 8, 6, interlace=1), idat, iend)),
            ("16 bits a channel past 4096 on a side", png(ihdr(4097, 1, 16, 6), idat, iend), 8192),
            ("another compression method", png(ihdr(4, 4, 8, 6, comp=1), idat, iend)),
            ("RGB at 4 bits", png(ihdr(4, 4, 4, 2), idat, iend)),
            ("a palette at 16 bits", png(ihdr(4, 4, 16, 3), idat, iend)),
            ("colour type 5", png(ihdr(4, 4, 8, 5), idat, iend)),
            ("data that inflates to a row more", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", zlib.compress(bytes(17 * 5))), iend)),
            ("data that inflates to a row less", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", zlib.compress(bytes(17 * 3))), iend)),
            ("a broken zlib checksum", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", bad_adler), iend)),
            ("raw deflate, no zlib header", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", z[2:]), iend)),
            ("filter 5", png(ihdr(4, 4, 8, 6), chunk(b"IDAT", zlib.compress(bytes([0] + [0] * 16) * 3 + bytes([5] + [0] * 16))), iend)),
            ("a palette index past the palette", png(ihdr(2, 1, 8, 3), chunk(b"PLTE", bytes(6)),
                                                     chunk(b"IDAT", zlib.compress(bytes([0, 1, 2]))), iend)),
            ("a palette image without a palette", png(ihdr(2, 1, 8, 3), chunk(b"IDAT", zlib.compress(bytes(3))), iend)),
            ("a palette of 4 bytes", png(ihdr(2, 1, 8, 3), chunk(b"PLTE", bytes(4)), chunk(b"IDAT", zlib.compress(bytes(3))), iend)),
            ("a tRNS past the palette", png(ihdr(2, 1, 8, 3), chunk(b"PLTE", bytes(6)), chunk(b"tRNS", bytes(3)),
                                            chunk(b"IDAT", zlib.compress(bytes(3))), iend)),
            ("an unknown critical chunk", png(ihdr(4, 4, 8, 6), chunk(b"ABCD", b"x"), idat, iend)),
            ("a length past the file", SIG + struct.pack(">I", 0xFFFFFFF0) + b"IHDR" + bytes(17)),
            ("a length over 2^31", SIG + struct.pack(">I", 0x80000001) + b"IHDR" + bytes(64)),
        ]
        for name, data, *cap in refused:
            out, _ = run(exe, tmp, data, *cap)
            if not out.startswith("refused: "):
                raise SystemExit("FAIL: %s: not refused (%s)" % (name, out))
        # the cap is the caller's: the same 4 x 65 image is taken under a larger one
        out, _ = run(exe, tmp, image(w=4, h=65, depth=8, ctype=6, rng=rng)[0], max_side=128)
        if out != "ok 4 65":
            raise SystemExit("FAIL: a larger cap: %s" % out)
        # random damage: decoded or refused, never a crash (the decoder exits 0 either way; a sanitizer's report is not 0)
        n = 0
        for i in range(300):
            data = bytearray(rng.choice(good))
            for _ in range(rng.randrange(1, 6)):
                k = rng.randrange(8, len(data))
                data[k] = rng.randrange(256)
            if i % 2:   # (half with their CRCs made right again, so the damage reaches the parser and inflate)
                at, fixed = 8, bytearray(data[:8])
                while at + 12 <= len(data):
                    ln = struct.unpack_from(">I", data, at)[0]
                    if at + 12 + ln > len(data):
                        break
                    kind, payload = bytes(data[at + 4:at + 8]), bytes(data[at + 8:at + 8 + ln])
                    fixed += chunk(kind, payload)
                    at += 12 + ln
                data = fixed + data[at:]
            run(exe, tmp, bytes(data))
            n += 1
            if i % 3 == 0:
                run(exe, tmp, bytes(data[:rng.randrange(8, len(data))]))
    print("png decode: ok (%d good images, %d refused, %d damaged)" % (len(cases), len(refused), n))


if __name__ == "__main__":
    main()
