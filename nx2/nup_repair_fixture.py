"""Authored zstd, single-texture BNTX, dictionary SARC and RESTBL fixtures; no game bytes."""
import struct
import zlib

import zstandard

from texture_repair import PAIRS


BAD, GOOD = list(PAIRS.items())[1]
BAD_REL = "Tex/" + BAD + ".bntx.zs"
GOOD_REL = "Tex/" + GOOD + ".bntx.zs"
TABLE_REL = "System/Resource/ResourceSizeTable.authored.rsizetable.zs"


def frame(data, dictionary=None):
    return zstandard.ZstdCompressor(dict_data=dictionary, write_checksum=True).compress(data)


def bntx(name):
    """A single authored 4x4 texture, with separate bounded container and texture names."""
    data = bytearray(0x400)
    data[:8] = b"BNTX\0\0\0\0"
    struct.pack_into("<IHH", data, 8, 0x00040000, 0xfeff, 0)
    struct.pack_into("<I", data, 0x10, 0x182)
    struct.pack_into("<I", data, 0x1c, len(data))
    data[0x20:0x24] = b"Ounc"
    struct.pack_into("<IQ", data, 0x24, 1, 0x40)
    struct.pack_into("<Q", data, 0x40, 0x50)
    data[0x50:0x54] = b"BRTI"
    struct.pack_into("<I", data, 0x54, 0x80)
    struct.pack_into("<H", data, 0x50 + 0x16, 1)
    struct.pack_into("<I", data, 0x50 + 0x1c, 0x2d01)
    struct.pack_into("<IIII", data, 0x50 + 0x24, 4, 4, 1, 1)
    struct.pack_into("<II", data, 0x50 + 0x50, 16, 512)
    struct.pack_into("<Q", data, 0x50 + 0x60, 0x120)
    struct.pack_into("<Q", data, 0x50 + 0x70, 0x1e0)
    struct.pack_into("<Q", data, 0x1e0, 0x200)
    for at, text in ((0x120, name), (0x180, name + ".bntx")):
        text = text.encode()
        struct.pack_into("<H", data, at, len(text))
        data[at + 2:at + 3 + len(text)] = text + b"\0"
    data[0x200:0x210] = bytes(range(16))
    return bytes(data)


def restbl(sizes=None):
    if sizes is None:
        sizes = {name: len(bntx(name)) + 280 for pair in PAIRS.items() for name in pair}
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


def resources(table=None, pack=None):
    table = restbl() if table is None else table
    raw_dictionary = table * 64 + b"authored repair dictionary" * 64
    dictionary = zstandard.ZstdCompressionDict(raw_dictionary)
    return {"Pack/ZsDic.pack.zs": frame(dictionary_pack(raw_dictionary) if pack is None else pack),
            TABLE_REL: frame(table, dictionary)}


def files():
    result = resources()
    for bad, good in PAIRS.items():
        result["Tex/" + bad + ".bntx.zs"] = bytes(128)
        result["Tex/" + good + ".bntx.zs"] = frame(bntx(good))
    return result
