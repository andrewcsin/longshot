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


# (the damaged texture: its pair. Two of the 23.3 GB dump's three damaged textures; the third, in Ganon's stage, has no
# known pair, so a build in this mode stops at it, saying so)
PAIRS = {
    "CmnTex_Map_Soil_FairyFountain_Floor_D_Nrm": "CmnTex_Map_Rock_FairyFountain_Floor_C_Nrm",
    "Rock_WaterTemple_Gate_M_01_Nrm": "Rock_WaterTemple_Gate_P_01_Nrm",
}
MAX_TEXTURE = 256 << 20
ALLOCATION_OVERHEAD = 280   # (a texture's RESTBL size: its decoded BNTX and this much more, ProjectReLink's figure)

# Block width, height and bytes of the BNTX texture formats (the format word's high byte) a normal map is stored in: the
# least each mip level takes, whatever its tiling. Any other format is refused.
BLOCKS = {0x0b: (1, 1, 4), 0x0c: (1, 1, 4),   # (R8G8B8A8, B8G8R8A8)
          0x1a: (4, 4, 8), 0x1b: (4, 4, 16), 0x1c: (4, 4, 16), 0x1d: (4, 4, 8), 0x1e: (4, 4, 16), 0x1f: (4, 4, 16),
          0x20: (4, 4, 16),   # (BC1 to BC7)
          0x2d: (4, 4, 16), 0x2e: (5, 4, 16), 0x2f: (5, 5, 16), 0x30: (6, 5, 16), 0x31: (6, 6, 16), 0x32: (8, 5, 16),
          0x33: (8, 6, 16), 0x34: (8, 8, 16), 0x35: (10, 5, 16), 0x36: (10, 6, 16), 0x37: (10, 8, 16),
          0x38: (10, 10, 16), 0x39: (12, 10, 16), 0x3a: (12, 12, 16)}   # (ASTC 4x4 to 12x12)
BRTI_SIZE = 0x78   # (the part of a BRTI read here)


def frame_dictionary(raw, dictionary):
    """The dictionary a frame is decoded with: the game's (zs.zsdic, its id checked) when the frame names one, else the one
    given (a frame made without a dictionary decodes with or without it). A frame naming another dictionary is refused"""
    wanted = zstandard.get_frame_parameters(raw).dict_id
    if wanted and (dictionary is None or dictionary.dict_id() != wanted):
        raise ValueError("the frame needs a zstd dictionary other than the game's zs.zsdic")
    return dictionary


def decode_frame(raw, limit, dictionary=None):
    """One complete frame, bounded even when its header advertises a content size."""
    size = zstandard.frame_content_size(raw)
    if size not in (zstandard.CONTENTSIZE_UNKNOWN, zstandard.CONTENTSIZE_ERROR) and size > limit:
        raise ValueError("zstd content exceeds the resource limit")
    return zstandard.ZstdDecompressor(dict_data=frame_dictionary(raw, dictionary)).decompress(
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


def game_dictionary(path_for):
    """The game's zs.zsdic, out of the dictionary SARC, its header and nodes checked first."""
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
    return zstandard.ZstdCompressionDict(dictionaries[0])


def allocations(path_for, dictionary, names):
    """The RESTBL allocation of each texture in names that has one ({name: size}), the whole table validated. Only those
    entries are kept: a table can hold millions of entries"""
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
    paths = {"Tex/%s.bntx" % name: name for name in names}
    wanted = {zlib.crc32(path.encode()) & 0xffffffff: name for path, name in paths.items()}
    sizes = {}
    last = -1
    for crc, size in struct.iter_unpack("<II", memoryview(table)[22:22 + 8 * hashed]):
        if crc <= last:
            raise ValueError("duplicate or unordered resource checksum")
        last = crc
        if crc in wanted:
            sizes[wanted[crc]] = size
    last = b""
    for at in range(22 + 8 * hashed, len(table), name_size + 4):
        name = table[at:at + name_size]
        stop = name.find(b"\0")
        if stop <= 0 or name[:stop] <= last or any(name[stop:]):
            raise ValueError("invalid named resource entry")
        last = name[:stop]
        path = last.decode("utf-8")
        if path in paths:   # (a named entry is the size of a path whose checksum another path shares)
            sizes[paths[path]] = struct.unpack_from("<I", table, at + name_size)[0]
    return sizes


def disjoint(start, end, regions):
    return all(end <= a or start >= b for a, b in regions)


def string_record(data, at, regions):
    """The length-prefixed, NUL-terminated string whose text starts at at, as (text, end); it must not overlap regions"""
    if not 0x42 <= at <= len(data) - 1:
        raise ValueError("invalid texture name pointer")
    length = struct.unpack_from("<H", data, at - 2)[0]
    end = at + length
    if not length or end >= len(data) or data[end] != 0:
        raise ValueError("invalid texture name bounds")
    if not disjoint(at - 2, end + 1, regions):
        raise ValueError("texture name overlaps metadata or image data")
    return data[at:end], end


def layout(data):
    """A single-texture BNTX in the game's layout, checked: (BRTI texture name, where its text starts, the container's
    file name, where that starts). The format must be one in BLOCKS, each mip level must hold at least its blocks inside
    the image data, the image data must not overlap the header, the BRTI or the mip table, and both names must be
    bounded records outside all of them"""
    if (len(data) < 0x40 or data[:8] != b"BNTX\0\0\0\0" or
            struct.unpack_from("<I", data, 0x1c)[0] != len(data) or
            data[0x20:0x24] not in (b"Ounc", b"NX  ")):
        raise ValueError("invalid BNTX header")
    count, info = struct.unpack_from("<IQ", data, 0x24)
    if count != 1 or not 0x40 <= info <= len(data) - 8:
        raise ValueError("not a single-texture BNTX")
    brti = struct.unpack_from("<Q", data, info)[0]
    if not 0x40 <= brti <= len(data) - BRTI_SIZE or data[brti:brti + 4] != b"BRTI":
        raise ValueError("invalid BRTI pointer")
    mip_count = struct.unpack_from("<H", data, brti + 0x16)[0]
    form = struct.unpack_from("<I", data, brti + 0x1c)[0] >> 8
    width, height, depth, layers = struct.unpack_from("<IIII", data, brti + 0x24)
    image_size = struct.unpack_from("<I", data, brti + 0x50)[0]
    mip_table = struct.unpack_from("<Q", data, brti + 0x70)[0]
    if form not in BLOCKS:
        raise ValueError("unsupported texture format")
    if (not 0 < mip_count <= 32 or not all((width, height, depth, layers)) or not image_size or
            not 0x40 <= mip_table <= len(data) - 8 * mip_count):
        raise ValueError("invalid texture payload metadata")
    metadata = [(0, 0x40), (info, info + 8), (brti, brti + BRTI_SIZE), (mip_table, mip_table + 8 * mip_count)]
    mips = struct.unpack_from("<%dQ" % mip_count, data, mip_table)
    image = mips[0]
    if not 0x40 <= image <= len(data) - image_size or not disjoint(image, image + image_size, metadata):
        raise ValueError("texture payload is outside the BNTX")
    block_width, block_height, block_bytes = BLOCKS[form]
    total = 0
    for level, offset in enumerate(mips):
        need = (-(-max(1, width >> level) // block_width) * -(-max(1, height >> level) // block_height) *
                max(1, depth >> level) * block_bytes)
        total += need
        stop = mips[level + 1] if level + 1 < mip_count else image + image_size
        if not image <= offset or offset + need > stop:
            raise ValueError("a mip level is outside the texture's image data")
    if total * layers > image_size:
        raise ValueError("the texture's image data is smaller than its mip levels")
    regions = metadata + [(image, image + image_size)]
    name_at = struct.unpack_from("<Q", data, brti + 0x60)[0] + 2   # (the BRTI points at the length, the header at the text)
    name, name_end = string_record(data, name_at, regions)
    file_at = struct.unpack_from("<I", data, 0x10)[0]
    file_name, _ = string_record(data, file_at, regions + [(name_at - 2, name_end + 1)])
    return name, name_at, file_name, file_at


def rename_texture(data, good, bad):
    """The donor's two name records, its BRTI texture name and its file name (the name or the name and ".bntx"), changed
    from good to bad; no other byte. Refused unless both records hold good and good occurs nowhere else"""
    good, bad = good.encode("ascii"), bad.encode("ascii")
    if len(good) != len(bad):
        raise ValueError("texture names do not match the replacement pair")
    name, name_at, file_name, file_at = layout(data)
    if name != good or file_name not in (good, good + b".bntx") or bad in data:
        raise ValueError("texture names do not match the replacement pair")
    found = []
    start = data.find(good)
    while start >= 0:
        found.append(start)
        start = data.find(good, start + 1)
    if sorted(found) != sorted({name_at, file_at}):
        raise ValueError("the texture's name is also outside its two name records")
    fixed = bytearray(data)
    for start in (name_at, file_at):
        fixed[start:start + len(good)] = bad
    fixed = bytes(fixed)
    if layout(fixed) != (bad, name_at, bad + file_name[len(good):], file_at) or good in fixed:
        raise ValueError("texture name replacement failed")
    return fixed


def replacement(bad, sizes, dictionary, path_for):
    """The damaged texture bad made from its pair: (the compressed file, the pair's decoded size, the allocation both have)"""
    good = PAIRS[bad]
    size = sizes.get(bad)
    if size is None or sizes.get(good) is None:
        raise ValueError("the pair has no resource size table entry")
    if size != sizes[good] or not ALLOCATION_OVERHEAD < size <= MAX_TEXTURE + ALLOCATION_OVERHEAD:
        raise ValueError("the pair's resource allocations differ")
    data = read_frame(path_for("Tex/%s.bntx.zs" % good), size - ALLOCATION_OVERHEAD, dictionary)
    if len(data) + ALLOCATION_OVERHEAD != size:
        raise ValueError("the pair's texture does not fill its resource allocation")
    fixed = rename_texture(data, good, bad)
    compressed = zstandard.ZstdCompressor(level=19, write_content_size=True, write_checksum=False).compress(fixed)
    if decode_frame(compressed, len(fixed)) != fixed:
        raise ValueError("replacement compression failed")
    return compressed, len(data), size
