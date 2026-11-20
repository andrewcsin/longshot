"""Size-checked stand-ins for the two known damaged textures, made only from the player's own files (nup.py
repair_texture_pairs, LONGSHOT_STAND_INS=pairs): the damaged texture's pair, checked against the game's resource size
table (the same allocation for both, the donor's payload filling it) and with its embedded names changed to the damaged
texture's, recompressed.

Adapted from ProjectReLink tools/dump_repair.py, GPL-3.0, at
90801cdf9d63353ba440b58cefeeaa6701f2b50f. No game data is included.
"""
import os
import struct
import zlib

import zstandard


PAIRS = {
    "CmnTex_Map_Soil_FairyFountain_Floor_D_Nrm": "CmnTex_Map_Rock_FairyFountain_Floor_C_Nrm",
    "Rock_WaterTemple_Gate_M_01_Nrm": "Rock_WaterTemple_Gate_P_01_Nrm",
}
MAX_TEXTURE = 256 << 20


def decode_frame(raw, limit, dictionary=None):
    """One complete frame, bounded even when its header advertises a content size."""
    size = zstandard.frame_content_size(raw)
    if size not in (zstandard.CONTENTSIZE_UNKNOWN, zstandard.CONTENTSIZE_ERROR) and size > limit:
        raise ValueError("zstd content exceeds the resource limit")
    return zstandard.ZstdDecompressor(dict_data=dictionary).decompress(
        raw, max_output_size=limit, allow_extra_data=False)


def read_frame(path, limit, dictionary=None):
    with open(path, "rb") as f:
        size = os.fstat(f.fileno()).st_size
        if size > limit + (1 << 20):
            raise ValueError("compressed resource exceeds the resource limit")
        raw = f.read(size + 1)
    if len(raw) != size:
        raise ValueError("compressed resource changed while being read")
    return decode_frame(raw, limit, dictionary)


def size_table(romfs, path_for):
    """Validate the dictionary SARC and RESTBL before trusting any allocation size."""
    pack = read_frame(path_for("Pack/ZsDic.pack.zs"), 64 << 20)
    if len(pack) < 0x28 or pack[:4] != b"SARC":
        raise ValueError("not a dictionary SARC")
    header, bom, size, data = struct.unpack_from("<HHII", pack, 4)
    if header != 0x14 or bom != 0xfeff or size != len(pack) or not 0x28 <= data <= len(pack):
        raise ValueError("invalid dictionary SARC header")
    if pack[header:header + 4] != b"SFAT":
        raise ValueError("missing dictionary SFAT")
    fat_size, count = struct.unpack_from("<HH", pack, header + 4)
    names = header + fat_size + 16 * count
    if fat_size != 12 or names + 8 > data or pack[names:names + 4] != b"SFNT":
        raise ValueError("invalid dictionary archive nodes")
    if struct.unpack_from("<H", pack, names + 4)[0] != 8:
        raise ValueError("invalid dictionary string table")
    dictionaries = []
    for i in range(count):
        attr, start, end = struct.unpack_from("<III", pack, header + fat_size + 16 * i + 4)
        name = names + 8 + (attr & 0xffffff) * 4
        if attr >> 24 != 1 or not names + 8 <= name < data or not 0 <= start < end <= len(pack) - data:
            raise ValueError("invalid dictionary archive entry")
        stop = pack.find(b"\0", name, data)
        if stop < 0:
            raise ValueError("unterminated dictionary name")
        if pack[name:stop] == b"zs.zsdic":
            dictionaries.append(pack[data + start:data + end])
    if len(dictionaries) != 1:
        raise ValueError("missing or ambiguous zs.zsdic")
    dictionary = zstandard.ZstdCompressionDict(dictionaries[0])
    folder = path_for("System/Resource")
    tables = [n for n in os.listdir(folder)
              if n.startswith("ResourceSizeTable.") and n.endswith(".rsizetable.zs")]
    if len(tables) != 1:
        raise ValueError("missing or ambiguous resource size table")
    table = read_frame(path_for("System/Resource/" + tables[0]), 256 << 20, dictionary)
    if len(table) < 22 or table[:6] != b"RESTBL":
        raise ValueError("not a RESTBL table")
    version, name_size, hashed, named = struct.unpack_from("<IIII", table, 6)
    if version != 1 or not 0 < name_size <= 4096 or len(table) != 22 + 8 * hashed + (name_size + 4) * named:
        raise ValueError("invalid RESTBL bounds")
    sizes = {}
    last = -1
    for i in range(hashed):
        crc, size = struct.unpack_from("<II", table, 22 + 8 * i)
        if crc <= last:
            raise ValueError("duplicate or unordered resource checksum")
        sizes[crc] = size
        last = crc
    named_sizes = {}
    last = b""
    for i in range(named):
        at = 22 + 8 * hashed + (name_size + 4) * i
        name = table[at:at + name_size]
        stop = name.find(b"\0")
        if stop <= 0 or name[:stop] <= last or any(name[stop:]):
            raise ValueError("invalid named resource entry")
        last = name[:stop]
        named_sizes[last.decode("utf-8")] = struct.unpack_from("<I", table, at + name_size)[0]
    return sizes, named_sizes


def allocation(table, name):
    path = "Tex/%s.bntx" % name
    hashed, named = table
    return named[path] if path in named else hashed[zlib.crc32(path.encode()) & 0xffffffff]


def texture_name(data):
    """The single texture's length-prefixed BRTI name, using the game's BNTX layout."""
    if (len(data) < 0x40 or data[:8] != b"BNTX\0\0\0\0" or
            struct.unpack_from("<I", data, 0x1c)[0] != len(data) or
            data[0x20:0x24] not in (b"Ounc", b"NX  ")):
        raise ValueError("invalid BNTX header")
    count, info = struct.unpack_from("<IQ", data, 0x24)
    if count != 1 or not 0x40 <= info <= len(data) - 8:
        raise ValueError("not a single-texture BNTX")
    brti = struct.unpack_from("<Q", data, info)[0]
    if not 0x40 <= brti <= len(data) - 0x78 or data[brti:brti + 4] != b"BRTI":
        raise ValueError("invalid BRTI pointer")
    mip_count = struct.unpack_from("<H", data, brti + 0x16)[0]
    dimensions = struct.unpack_from("<IIII", data, brti + 0x24)
    image_size = struct.unpack_from("<I", data, brti + 0x50)[0]
    mip_table = struct.unpack_from("<Q", data, brti + 0x70)[0]
    if not mip_count or not all(dimensions) or not image_size or not 0x40 <= mip_table <= len(data) - 8 * mip_count:
        raise ValueError("invalid texture payload metadata")
    mips = struct.unpack_from("<%dQ" % mip_count, data, mip_table)
    if (not 0x40 <= mips[0] <= len(data) - image_size or
            any(not mips[0] <= offset < mips[0] + image_size for offset in mips) or
            any(a >= b for a, b in zip(mips, mips[1:]))):
        raise ValueError("texture payload is outside the BNTX")
    name = struct.unpack_from("<Q", data, brti + 0x60)[0]
    if not 0x40 <= name <= len(data) - 3:
        raise ValueError("invalid texture name pointer")
    length = struct.unpack_from("<H", data, name)[0]
    end = name + 2 + length
    if not length or end >= len(data) or data[end] != 0:
        raise ValueError("invalid texture name bounds")
    if not (end < brti or name >= brti + 0x78) or not (end < info or name >= info + 8):
        raise ValueError("texture name overlaps metadata")
    if not (end < mips[0] or name >= mips[0] + image_size):
        raise ValueError("texture name overlaps image data")
    return data[name + 2:end], name + 2, (info, brti)


def rename_texture(data, good, bad):
    """Change only complete, bounded name strings; never a substring of texture data."""
    good, bad = good.encode("ascii"), bad.encode("ascii")
    name, at, (info, brti) = texture_name(data)
    if len(good) != len(bad) or name != good or bad in data:
        raise ValueError("texture names do not match the replacement pair")
    # BRTI's texture name and the container's filename are the only supported name records. Even an apparent
    # length-prefixed match elsewhere (for example in pixel data) must not be silently mutated.
    allowed = {at, struct.unpack_from("<I", data, 0x10)[0]}
    spans = []
    start = 0
    while True:
        start = data.find(good, start)
        if start < 0:
            break
        if start < 0x42 or start not in allowed:
            raise ValueError("name outside the string data")
        length = struct.unpack_from("<H", data, start - 2)[0]
        end = start + length
        if (length not in (len(good), len(good) + 5) or end >= len(data) or data[end] != 0 or
                data[start + len(good):end] not in (b"", b".bntx") or
                not (end < brti or start - 2 >= brti + 0x78) or
                not (end < info or start - 2 >= info + 8)):
            raise ValueError("unbounded or ambiguous embedded texture name")
        spans.append(start)
        start += len(good)
    if at not in spans:
        raise ValueError("missing embedded texture name")
    fixed = bytearray(data)
    for start in spans:
        fixed[start:start + len(good)] = bad
    fixed = bytes(fixed)
    if len(fixed) != len(data) or texture_name(fixed)[0] != bad or good in fixed:
        raise ValueError("texture name replacement failed")
    return fixed


def replacement(romfs, bad, table, path_for):
    good = PAIRS[bad]
    size = allocation(table, bad)
    if size != allocation(table, good) or not 280 < size <= MAX_TEXTURE + 280:
        raise ValueError("replacement resource allocations differ")
    donor = path_for("Tex/%s.bntx.zs" % good)
    data = read_frame(donor, size - 280)
    if len(data) + 280 != size:
        raise ValueError("texture payload does not fit its resource allocation")
    fixed = rename_texture(data, good, bad)
    compressed = zstandard.ZstdCompressor(level=19, write_content_size=True, write_checksum=False).compress(fixed)
    if decode_frame(compressed, len(fixed)) != fixed:
        raise ValueError("replacement compression failed")
    return donor, compressed
