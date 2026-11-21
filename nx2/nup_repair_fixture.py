"""Authored zstd, single-texture BNTX, dictionary SARC and RESTBL fixtures; no game bytes."""
import struct
import zlib

import zstandard


# (the two pairs as the tests expect them, written out here rather than taken from texture_repair.PAIRS: a wrong donor
# choice there then fails the tests)
PAIRS = (("CmnTex_Map_Soil_FairyFountain_Floor_D_Nrm", "CmnTex_Map_Rock_FairyFountain_Floor_C_Nrm"),
         ("Rock_WaterTemple_Gate_M_01_Nrm", "Rock_WaterTemple_Gate_P_01_Nrm"))
BAD, GOOD = PAIRS[1]
BAD_REL = "Tex/" + BAD + ".bntx.zs"
GOOD_REL = "Tex/" + GOOD + ".bntx.zs"
TABLE_REL = "System/Resource/ResourceSizeTable.authored.rsizetable.zs"

# (where bntx puts each part, for the tests that break one)
BRTI, NAME, FILE_NAME, MIP_TABLE, IMAGE = 0x50, 0x120, 0x180, 0x1e0, 0x200
PIXELS = bytes(range(16))


def frame(data, dictionary=None):
    return zstandard.ZstdCompressor(dict_data=dictionary, write_checksum=True).compress(data)


def bntx(name, pixels=PIXELS):
    """A single authored 4x4 ASTC 4x4 texture (one 16-byte block), with separate bounded container and texture names."""
    data = bytearray(0x400)
    data[:8] = b"BNTX\0\0\0\0"
    struct.pack_into("<IHH", data, 8, 0x00040000, 0xfeff, 0)
    struct.pack_into("<I", data, 0x10, FILE_NAME + 2)
    struct.pack_into("<I", data, 0x1c, len(data))
    data[0x20:0x24] = b"Ounc"
    struct.pack_into("<IQ", data, 0x24, 1, 0x40)
    struct.pack_into("<Q", data, 0x40, BRTI)
    data[BRTI:BRTI + 4] = b"BRTI"
    struct.pack_into("<I", data, BRTI + 4, 0x80)
    struct.pack_into("<H", data, BRTI + 0x16, 1)
    struct.pack_into("<I", data, BRTI + 0x1c, 0x2d01)
    struct.pack_into("<IIII", data, BRTI + 0x24, 4, 4, 1, 1)
    struct.pack_into("<II", data, BRTI + 0x50, len(pixels), 512)
    struct.pack_into("<Q", data, BRTI + 0x60, NAME)
    struct.pack_into("<Q", data, BRTI + 0x70, MIP_TABLE)
    struct.pack_into("<Q", data, MIP_TABLE, IMAGE)
    for at, text in ((NAME, name), (FILE_NAME, name + ".bntx")):
        text = text.encode()
        struct.pack_into("<H", data, at, len(text))
        data[at + 2:at + 3 + len(text)] = text + b"\0"
    data[IMAGE:IMAGE + len(pixels)] = pixels
    return bytes(data)


def restbl(sizes=None):
    if sizes is None:
        sizes = {name: len(bntx(name)) + 280 for pair in PAIRS for name in pair}
    entries = sorted((zlib.crc32(("Tex/%s.bntx" % name).encode()) & 0xffffffff, size)
                     for name, size in sizes.items())
    return struct.pack("<6sIIII", b"RESTBL", 1, 160, len(entries), 0) + b"".join(
        struct.pack("<II", crc, size) for crc, size in entries)


def dictionary_pack(dictionary, name=b"zs.zsdic"):
    data = bytearray(0x50)
    data[:4] = b"SARC"
    struct.pack_into("<HHIIHH", data, 4, 0x14, 0xfeff, len(data) + len(dictionary), len(data), 0x100, 0)
    struct.pack_into("<4sHHI", data, 0x14, b"SFAT", 12, 1, 0x65)
    struct.pack_into("<IIII", data, 0x20, 0, 0x01000000, 0, len(dictionary))
    struct.pack_into("<4sHH", data, 0x30, b"SFNT", 8, 0)
    data[0x38:0x39 + len(name)] = name + b"\0"
    return bytes(data) + dictionary


def raw_dictionary(table=None):
    """The authored zs.zsdic's content: the table and the textures in it, so frames made with it need it to decode"""
    table = restbl() if table is None else table
    return (table * 64 + b"".join(bntx(name) for pair in PAIRS for name in pair) +
            b"authored repair dictionary" * 64)


def dictionary(table=None):
    return zstandard.ZstdCompressionDict(raw_dictionary(table))


def resources(table=None, pack=None):
    table = restbl() if table is None else table
    return {"Pack/ZsDic.pack.zs": frame(dictionary_pack(raw_dictionary(table)) if pack is None else pack),
            TABLE_REL: frame(table, dictionary(table))}


def files():
    result = resources()
    for bad, good in PAIRS:
        result["Tex/" + bad + ".bntx.zs"] = bytes(128)
        result["Tex/" + good + ".bntx.zs"] = frame(bntx(good))
    return result
