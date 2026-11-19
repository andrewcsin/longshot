"""The texture index (nx2/texture_index.py), on BNTX files made here: each BRTI's name, format, size, kind, data offset and
signature as the build writes them; files that are not BNTX or whose fields run past the end; the index made again only when
the RomFS changed; the names a pack's author is shown (the short form only for a name one file has); spike S5's log check;
and the hashes against XXH64's published values. No game data: every file is synthetic.

    python -I tests/test_texture_index.py
"""
import io
import os
import random
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import texture_index  # noqa: E402

VIEW = {"2d": 1, "array": 5, "3d": 2, "cube": 3}


def bntx(textures):
    """A Switch 2 BNTX as nx2/texture_index.py reads one: textures [(name, data bytes, kind, fmt, w, h, levels)]"""
    count = len(textures)
    info = 0x40
    brti = (info + 8 * count + 0xFF) & ~0xFF
    names = brti + 0x100 * count
    blob = bytearray(names + 64 * count + 8 * count)
    mips = names + 64 * count
    data_at = (len(blob) + 0x1FF) & ~0x1FF
    blob += bytes(data_at - len(blob))
    blob[0:4] = b"BNTX"
    struct.pack_into("<I", blob, 0x24, count)
    struct.pack_into("<Q", blob, 0x28, info)
    for i, (name, data, kind, fmt, w, h, levels) in enumerate(textures):
        p = brti + 0x100 * i
        struct.pack_into("<Q", blob, info + 8 * i, p)
        blob[p:p + 4] = b"BRTI"
        struct.pack_into("<H", blob, p + 0x16, levels)
        struct.pack_into("<I", blob, p + 0x1C, fmt)
        depth, layers = (4, 1) if kind == "3d" else (1, 6) if kind == "cube" else (1, 3) if kind == "array" else (1, 1)
        struct.pack_into("<IIII", blob, p + 0x24, w, h, depth, layers)
        struct.pack_into("<I", blob, p + 0x50, len(data))
        blob[p + 0x5C] = VIEW[kind]
        no = names + 64 * i
        raw = name.encode("utf-8")
        struct.pack_into("<H", blob, no, len(raw))
        blob[no + 2:no + 2 + len(raw)] = raw
        struct.pack_into("<Q", blob, p + 0x60, no)
        struct.pack_into("<Q", blob, mips + 8 * i, len(blob))
        struct.pack_into("<Q", blob, p + 0x70, mips + 8 * i)
        blob += data + bytes(0x200 - len(data) % 0x200)   # (padding after the data, as the files have)
    return bytes(blob)


def data(n, seed):
    rng = random.Random(seed)
    return bytes(rng.getrandbits(8) for _ in range(n))


def romfs(root, files):
    """files: {rel: [textures]} written as <root>/<rel> (plain BNTX: the tests' read() takes them as they are)"""
    for rel, textures in files.items():
        path = Path(root) / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(bntx(textures))


def plain_read(path):
    with open(path, "rb") as f:
        return f.read()


GAME = {
    "Tex/Grass_A_Alb.bntx.zs": [("Grass_A_Alb", data(4096, 1), "2d", 0x2D06, 64, 64, 1)],
    "Tex/Rock_B_Nrm.bntx.zs": [("Rock_B_Nrm", data(177152, 2), "2d", 0x1E01, 512, 512, 10)],
    "Tex/Sky_Cube.bntx.zs": [("Sky_Cube", data(6144, 3), "cube", 0x2001, 32, 32, 1)],
    "UI/Layout/Common.bntx.zs": [("Btn_A", data(1024, 4), "2d", 0x0B01, 16, 16, 1),
                                 ("Shared_Name", data(2048, 5), "2d", 0x0B01, 32, 16, 1),
                                 ("Arr", data(3072, 6), "array", 0x0B01, 16, 16, 1)],
    "UI/Other.bntx.zs": [("Shared_Name", data(2048, 7), "2d", 0x0B01, 32, 16, 1)],
}


def fail(what):
    raise SystemExit("FAIL: " + what)


def main():
    # ---- the hashes ----
    x = texture_index.xxh64
    if x(b"") != 0xEF46DB3751D8E999 or x(b"a") != 0xD24EC4F1A98C6E5B or x(b"abc") != 0x44BC2CF5AD770999:
        fail("XXH64's published values")
    if x(b"The quick brown fox jumps over the lazy dog") != 0x0B242D361FDA71BC:
        fail("XXH64 over 32 bytes")
    d = data(5000, 9)
    if texture_index.full_hash(d) != x(d, len(d)) | 1:
        fail("full_hash: one piece seeded with its length, the low bit set")
    if texture_index.signature(10, d) == texture_index.signature(11, d):
        fail("the signature holds the size")

    # ---- the BRTIs ----
    b = bntx(GAME["UI/Layout/Common.bntx.zs"])
    got = texture_index.brti_entries(b)
    if [(e[0], e[5], e[7]) for e in got] != [("Btn_A", "2d", 1024), ("Shared_Name", "2d", 2048), ("Arr", "array", 3072)]:
        fail("the textures of a BNTX: %r" % got)
    name, fmt, w, h, levels, kind, off, size = got[1]
    if b[off:off + size] != GAME["UI/Layout/Common.bntx.zs"][1][1] or (fmt, w, h, levels) != (0x0B01, 32, 16, 1):
        fail("a texture's data offset and fields")
    if texture_index.brti_entries(b"BNTY" + b[4:]) or texture_index.brti_entries(b[:0x20]):
        fail("not a BNTX: no textures")
    cut = texture_index.brti_entries(b[:off + 100])
    if [e[0] for e in cut] != ["Btn_A"]:
        fail("a texture whose data runs past the end is left out, the others kept: %r" % [e[0] for e in cut])
    bad = bytearray(b)
    struct.pack_into("<Q", bad, 0x40, len(bad) + 8)   # (the first BRTI's place past the end)
    if [e[0] for e in texture_index.brti_entries(bytes(bad))] != ["Shared_Name", "Arr"]:
        fail("a BRTI pointer past the end is skipped")
    bad = bytearray(b)
    struct.pack_into("<I", bad, 0x24, 1 << 30)   # (a count far past what the table holds)
    if len(texture_index.brti_entries(bytes(bad))) != 3:
        fail("a huge count reads only what is there")
    lines = texture_index.index_lines("UI/Layout/Common.bntx.zs", b)
    cols = lines[0].rstrip("\n").split("\t")
    if len(cols) != 10 or int(cols[9], 16) != texture_index.signature(1024, GAME["UI/Layout/Common.bntx.zs"][0][1]):
        fail("an index line: %r" % lines[0])

    with tempfile.TemporaryDirectory(prefix="texture-index-") as tmp:
        tmp = Path(tmp)
        rom, game = tmp / "romfs", tmp / "game"
        game.mkdir()
        romfs(rom, GAME)
        (rom / "Tex" / "notes.txt").write_text("not a texture")
        (rom / "Tex" / "Broken.bntx.zs").write_bytes(b"BNTX" + bytes(10))
        # ---- the index, and made again only when the RomFS changed ----
        n = texture_index.build(str(rom), str(game), read=plain_read)
        if n != 7:
            fail("7 textures indexed, not %r" % n)
        if texture_index.build(str(rom), str(game), read=plain_read) is not None:
            fail("the same RomFS: the index is kept")
        first = (game / "texture_index.txt").read_text(encoding="utf-8").splitlines()[0]
        if not first.startswith("# longshot texture index 1 "):
            fail("the first line: " + first)
        os.utime(rom / "UI/Other.bntx.zs", ns=(1, 1))
        if texture_index.build(str(rom), str(game), read=plain_read) != 7:
            fail("a file changed: the index is made again")
        entries = texture_index.read_index(str(game))
        rock = [e for e in entries if e.name == "Rock_B_Nrm"][0]
        if (rock.file, rock.size, rock.levels, rock.kind) != ("Tex/Rock_B_Nrm.bntx.zs", 177152, 10, "2d"):
            fail("an entry read back")
        if rock.signature != texture_index.signature(177152, GAME["Tex/Rock_B_Nrm.bntx.zs"][0][1]):
            fail("an entry's signature is its data's")
        # ---- the names an author is shown ----
        out = io.StringIO()
        shown = texture_index.list_names(str(game), out=out)
        text = out.getvalue()
        if shown != 5 or "Sky_Cube" in text or "Arr" in text:
            fail("only replaceable textures are listed by default:\n" + text)
        if "textures/Grass_A_Alb.png" not in text or "textures/Tex/Grass_A_Alb/Grass_A_Alb.png" not in text:
            fail("a unique name: its short and long forms")
        if "textures/Shared_Name.png" in text or "textures/UI/Other/Shared_Name.png" not in text or "use the long form" not in text:
            fail("a name two files have: the long form only")
        out = io.StringIO()
        if texture_index.list_names(str(game), match="*_nrm", out=out) != 1:
            fail("--match takes a glob, any case")
        if texture_index.list_names(str(game), every=True, out=io.StringIO()) != 7:
            fail("--all lists every texture")
        # ---- S5's check ----
        rock_hash = texture_index.full_hash(GAME["Tex/Rock_B_Nrm.bntx.zs"][0][1])
        grass = GAME["Tex/Grass_A_Alb.bntx.zs"][0][1]
        line = "vk: texture hash #%d gpu 0x%x NVN 0x%x %dx%d levels %d%s size %d xxh64 %016x sig %016x\n"
        log1, log2 = tmp / "a.txt", tmp / "b.txt"
        log1.write_text(line % (1, 0x10000, 0x2d, 512, 512, 10, " ASTC", 177152, rock_hash, rock.signature) +
                        line % (2, 0x20000, 0x2d, 64, 64, 1, " ASTC", 4096, 0x1234567, texture_index.signature(4096, grass)) +
                        line % (3, 0x30000, 0x25, 8, 8, 1, "", 256, 0x77, 0x88) + "other lines\n")
        log2.write_text(line % (9, 0x90000, 0x2d, 512, 512, 10, " ASTC", 177152, rock_hash, rock.signature))
        out = io.StringIO()
        known, same, differ = texture_index.check_logs([str(log1), str(log2)], str(game), str(rom), out=out,
                                                       read=lambda rel: plain_read(rom / rel))
        if (known, same, differ) != (2, 1, 1):
            fail("S5's check: %r\n%s" % ((known, same, differ), out.getvalue()))
        if "both runs: 1 hashes in common" not in out.getvalue() or "different: Tex/Grass_A_Alb.bntx.zs" not in out.getvalue():
            fail("S5's check's report:\n" + out.getvalue())
    print("texture index: ok")


if __name__ == "__main__":
    main()
