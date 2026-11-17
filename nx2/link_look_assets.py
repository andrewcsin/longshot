"""(longshot) Link's colours, the builder's side: python -I nx2/link_look_assets.py --romfs R --out GAME [--force]

The player picks the colour of Link's tunic in the Insert menu; the renderer recolours the tunic's textures when it uploads them
(gpu/vk/link_look.cpp). This makes what it needs from the player's own RomFS, at build time, into the game folder GAME:

  look/recipes.txt   one line for each texture of Link's tunic: the XXH64 of its image bytes, its size, shape, format and the
                     tones that change (gpu/vk/link_look_recipes.h reads it; how the renderer finds the textures: by their texels)
  mods/00-longshot-link-look/romfs/...
                     private copies for the models that share one of those textures by name (Mido and the ocarina holder share
                     Link's tile), so they stay in the game's colours: the model with the texture's name changed in place (same
                     length, so every offset stays), and the texture under that name with one marked byte, so its texels are
                     not Link's. A mod folder (docs/mods.md): host/mods.c lays it over the game's own files, and nothing in the
                     RomFS is written.
  look/sizes.txt     the resource size table's row for the new texture file ("path size": nx2/prompt_assets.py --extra-sizes
                     puts it in prompts/rsizetable.zs, which host/prompts.c serves, or merges into a mod's own table)
  look/stamp.json    what this was made from and what it made: the next build leaves everything alone when both are unchanged

Which models share which texture was read from the player's files (the whole RomFS, every .zs through its dictionary, searched for
each name and for each image's bytes: reports in the issue that made this); it is data below, with the reasons. A copy is only made
of a model that names the shared texture as a material's texture (the string pool entry, its one place in a material's texture
list), and every refusal says why. A build that cannot make any of it leaves nothing behind: the game keeps its own colours.

The files are made of the player's game files, so they stay on the player's PC (CONTRIBUTING.md)."""
import argparse
import dataclasses
import hashlib
import json
import os
import shutil
import struct
import sys
import traceback
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = "00-longshot-link-look"   # (sorts first: any other mod's file wins over ours)
RECIPES = "look/recipes.txt"
SIZES = "look/sizes.txt"
STAMP = "look/stamp.json"
RECIPES_HEAD = "# longshot link look recipes 1"
PART = "tunic"

# CoopLookPaint::Tone (gpu/vk/coop_look_paint.h), the bit numbers of the tones the Kokiri tunic's green, yellow and cyan end colours
# have; tests/test_link_look_assets.py reads the enum and fails when they move
TONE_BITS = {"green": 6, "yellow": 5, "cyan": 7}
TUNIC_TONES = sum(1 << b for b in TONE_BITS.values())

ZS_LEVEL = 19   # (the game's own frames: single segment, content size in the header, no checksum; level 19 makes the same header)


class LookError(Exception):
    """why this build leaves Link's colours out: said in the log, nothing left behind"""


class Skip(LookError):
    """why one model is left as the game has it"""


@dataclasses.dataclass(frozen=True)
class Plan:
    tunic: tuple      # Link's tunic textures (Tex/<name>.bntx.zs), one recipe each
    renames: dict     # a shared texture's name -> its private copy's name (the same length)
    copied: tuple     # the models (Model/<name>.bfres.zs) that name a shared texture and are not Link's: they get private copies
    link_own: tuple   # Link's own models: never copied

    def check(self):
        for old, new in self.renames.items():
            if len(old) != len(new) or old == new:
                raise LookError("the private name %s is not a name of the same length as %s" % (new, old))
            if old not in self.tunic:
                raise LookError("%s is renamed but is not one of Link's textures" % old)
            if new in self.tunic:
                raise LookError("the private name %s is one of Link's textures" % new)
        for names, what in ((self.tunic, "textures"), (self.copied, "copied models")):
            if len(set(names)) != len(names):
                raise LookError("a name is twice in the list of %s" % what)
        both = sorted(set(self.copied) & set(self.link_own))
        if both:
            raise LookError("%s is one of Link's own models and would be copied: his models follow his colour" % both[0])


# Link's tunic textures, as the game names them (Tex/<name>.bntx.zs). Each is named by Link's models (Player_Child, Player_Adult, ...)
# and each one's image bytes are in no other file of the RomFS (read in the player's files: every file, every .zs through its
# dictionary), so the renderer, which finds a texture by its texels, finds Link's and nothing else.
TUNIC = (
    "Angin_Tile_A_Alb",                 # the tunic's weave, BC3: the cap and tunic of both ages (the child's cloth, the adult's tunic and cap)
    "Angin_Tile_A_Dark_Alb",            # the child's darker weave, ASTC: his body, which a lighter weave alone left green
    "Mt_Vest_Player_Child_Alb",         # the child's vest, ASTC
    "Mt_Cloth_Parts_Player_Child_Alb",  # the child's cloth parts, ASTC
    "Mt_PantsParts_Player_Child_Alb",   # the child's trousers' parts, BC1
    "Mt_Vest_Player_Adult_Alb",         # the adult's lower tunic and back, ASTC
    "Mt_Angin_Acs_Player_Adult_Alb",    # the adult's rope and hood parts, BC1
)

# The models that name a texture of Link's as a material's texture and are not Link's: they would turn Link's colour with him (Mido's
# cap and trousers did in the game's first test), so each gets a private copy (a model of the same name in our mod folder, which
# host/mods.c lays over the game's) whose texture is a copy of the same name changed, same length, and a texel marked.
# Read in the player's RomFS: the exact names in every model's string pool and the image bytes of each texture in every file. Not
# on this list, on purpose: Npc_Kokiri_WC_Saria (her own Npc_Kokiri_WC_Saria_Angin_Tile_A_Dark_Alb and ..._Light_Alb) and
# Obj_Kokiri_Bed_A (its own Cloth_Kokiri_Angin_Tile_A_Alb) only have Link's name as a part of a longer one.
COPIED = (
    "Npc_Kokiri_MC_Mido.Npc_Kokiri_MC_Mido",                          # Mido: Angin_Tile_A_Alb (his cap and trousers)
    "Item_OcarinaHolder_Fairy.Item_OcarinaHolder_Fairy",              # the holder of the Fairy Ocarina on Link's belt: Angin_Tile_A_Alb
)

# Never copied: the models that are Link's or his tunic's, which follow the colour he is given
LINK_OWN = (
    "Player_Child.Player_Child", "Player_Child_Op.Player_Child_Op",   # the child, in play and in the opening
    "Player_Adult.Player_Adult", "Player_Adult_Dark.Player_Adult_Dark",   # the adult, and the dark one
    "Obj_Armor_Child_Normal.Obj_Armor_Child_Normal", "Obj_Armor_Adult_Normal.Obj_Armor_Adult_Normal",   # the tunic as an item
    "Dm_Obj_ChildHat_A.Dm_Obj_ChildHat_A_01",   # the cap in the cutscenes: Link's cap
)

# The new name of a shared texture: the same length, one letter of the tile's name changed (as daurosk's puppet pack names its
# copies, whose letters are R O Y C B P M W K S G; this one is not among them)
RENAMES = {"Angin_Tile_A_Alb": "Angin_Tile_L_Alb"}

DEFAULT_PLAN = Plan(tunic=TUNIC, renames=RENAMES, copied=COPIED, link_own=LINK_OWN)
DEFAULT_PLAN.check()


# ---------------------------------------------------------------------------------------------------------------- hashing

def xxh64(data, seed=0):
    """XXH64 (Yann Collet's, BSD-2), what gpu/vk/astc_reuse.h hashes a texture's bytes with: tests/test_link_look_assets.py compiles the
    renderer's and compares"""
    P1, P2, P3, P4, P5 = 0x9E3779B185EBCA87, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9, 0x85EBCA77C2B2AE63, 0x27D4EB2F165667C5
    M = (1 << 64) - 1
    data = memoryview(data)

    def rotl(x, r):
        return ((x << r) | (x >> (64 - r))) & M

    def rnd(acc, v):
        return (rotl((acc + v * P2) & M, 31) * P1) & M

    def merge(acc, v):
        return (((acc ^ rnd(0, v)) * P1) + P4) & M
    n, p = len(data), 0
    if n >= 32:
        v1, v2, v3, v4 = (seed + P1 + P2) & M, (seed + P2) & M, seed & M, (seed - P1) & M
        stripe = struct.Struct("<4Q")
        for p in range(0, n - 31, 32):
            a, b, c, d = stripe.unpack_from(data, p)
            v1, v2, v3, v4 = rnd(v1, a), rnd(v2, b), rnd(v3, c), rnd(v4, d)
        p = n - n % 32
        h = (rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18)) & M
        for v in (v1, v2, v3, v4):
            h = merge(h, v)
    else:
        h = (seed + P5) & M
    h = (h + n) & M
    while p + 8 <= n:
        h = ((rotl(h ^ rnd(0, struct.unpack_from("<Q", data, p)[0]), 27) * P1) + P4) & M
        p += 8
    if p + 4 <= n:
        h = ((rotl(h ^ ((struct.unpack_from("<I", data, p)[0] * P1) & M), 23) * P2) + P3) & M
        p += 4
    while p < n:
        h = (rotl(h ^ ((data[p] * P5) & M), 11) * P1) & M
        p += 1
    h ^= h >> 33
    h = (h * P2) & M
    h ^= h >> 29
    h = (h * P3) & M
    h ^= h >> 32
    return h


def sha256(data):
    return hashlib.sha256(data).hexdigest()


# ---------------------------------------------------------------------------------------------------------------- zstd

def sarc_entries(data):
    """a SARC's files: [(name, start, end)] (the little-endian layout of the game's archives)"""
    if data[:4] != b"SARC" or data[6:8] != b"\xff\xfe":
        raise LookError("not a little-endian SARC")
    header, base = struct.unpack_from("<H", data, 4)[0], struct.unpack_from("<I", data, 12)[0]
    if data[header:header + 4] != b"SFAT":
        raise LookError("a SARC without its file table")
    count = struct.unpack_from("<H", data, header + 6)[0]
    names = header + 12 + 16 * count + 8   # (after SFNT's header)
    out = []
    for i in range(count):
        _, attr, start, end = struct.unpack_from("<IIII", data, header + 12 + 16 * i)
        at = names + 4 * (attr & 0xFFFFFF)
        out.append((bytes(data[at:data.index(b"\0", at)]).decode("utf-8"), base + start, base + end))
    return out


def zs_dictionaries(romfs):
    """{dictionary id: its bytes} of Pack/ZsDic.pack.zs (a SARC of zstd dictionaries, itself a frame made without one): the id a
    frame names is the one stored after the dictionary's magic"""
    import zstandard
    path = os.path.join(romfs, "Pack", "ZsDic.pack.zs")
    try:
        with open(path, "rb") as f:
            pack = zstandard.ZstdDecompressor().decompress(f.read(), max_output_size=1 << 28)
        found = {}
        for name, start, end in sarc_entries(pack):
            d = pack[start:end]
            if d[:4] == b"\x37\xa4\x30\xec":
                found[struct.unpack_from("<I", d, 4)[0]] = d
    except (OSError, zstandard.ZstdError, ValueError, struct.error, IndexError) as e:
        raise LookError("Pack/ZsDic.pack.zs (the game's zstd dictionaries) cannot be read in %s: %s" % (romfs, e))
    if not found:
        raise LookError("Pack/ZsDic.pack.zs holds no zstd dictionary")
    return found


def unzs(raw, dictionaries, what):
    """(the content of a zstd frame, the dictionary id it names: 0 none)"""
    import zstandard
    try:
        fp = zstandard.get_frame_parameters(raw)
        if fp.dict_id and fp.dict_id not in dictionaries:
            raise LookError("%s wants zstd dictionary %d, which Pack/ZsDic.pack.zs does not have" % (what, fp.dict_id))
        d = zstandard.ZstdDecompressor(dict_data=zstandard.ZstdCompressionDict(dictionaries[fp.dict_id]) if fp.dict_id else None)
        # (one call into a buffer of the frame's stated size, as the game does; a frame that states none is read as a stream)
        data = d.decompress(raw) if zstandard.frame_content_size(raw) > 0 else d.stream_reader(raw).read()
    except zstandard.ZstdError as e:
        raise LookError("%s is not a zstd frame this can read: %s" % (what, e))
    return data, fp.dict_id


def read_zs(romfs, rel, dictionaries):
    try:
        with open(os.path.join(romfs, rel), "rb") as f:
            raw = f.read()
    except OSError as e:
        raise LookError("%s cannot be read: %s" % (rel, e.strerror or e))
    return unzs(raw, dictionaries, rel)


def zs(data, dict_id, dictionaries, what):
    """data as a frame made as the game's: with the content size, no checksum, the dictionary id of the file it replaces; read back
    to make sure it is the same bytes"""
    import zstandard
    dic = zstandard.ZstdCompressionDict(dictionaries[dict_id]) if dict_id else None
    frame = zstandard.ZstdCompressor(level=ZS_LEVEL, dict_data=dic, write_content_size=True, write_checksum=False,
                                     write_dict_id=True).compress(data)
    fp = zstandard.get_frame_parameters(frame)
    if fp.dict_id != dict_id or fp.content_size != len(data) or unzs(frame, dictionaries, what)[0] != data:
        raise LookError("%s did not come back from zstd as it went in" % what)
    return frame


# ---------------------------------------------------------------------------------------------------------------- BNTX

def paint_format(fmt):
    """the paint code's format (gpu/vk/coop_look_paint.h FormatOf: the high byte of a BNTX format: 0x1a BC1, 0x1c BC3, 0x2d to 0x3a
    ASTC of any block size), or None for a texture it cannot recolour"""
    kind = fmt >> 8
    if kind == 0x1A:
        return "bc1"
    if kind == 0x1C:
        return "bc3"
    if 0x2D <= kind <= 0x3A:
        return "astc"
    return None


def parse_bntx(data):
    """a BNTX's textures: [{name, name_at, fmt, width, height, depth, array, mips, size, offset, brti}]. The layout of this game's
    (container tag "Ounc", as "NX  "): the header's count and the table of BRTI blocks; in a BRTI the format, the shape, the
    first image's size at +0x50 (the Switch's BNTX has the size of all of them there as well), the name's address at +0x60 and the
    table of the levels' offsets at +0x70. The names are length-prefixed strings in the _STR block"""
    try:
        if data[:4] != b"BNTX" or data[12:14] != b"\xff\xfe" or data[0x20:0x24] not in (b"NX  ", b"Ounc"):
            raise LookError("not a BNTX of the kind this knows")
        count, = struct.unpack_from("<I", data, 0x24)
        infos, = struct.unpack_from("<Q", data, 0x28)
        out = []
        for i in range(count):
            brti, = struct.unpack_from("<Q", data, infos + 8 * i)
            if data[brti:brti + 4] != b"BRTI":
                raise LookError("a texture without its BRTI block")
            (_, _, _, _, mips, _, fmt, _, width, height, depth, array, _) = struct.unpack_from("<BBHHHIIIIIIII", data, brti + 0x10)
            size, = struct.unpack_from("<I", data, brti + 0x50)
            name_at, = struct.unpack_from("<Q", data, brti + 0x60)
            ptrs, = struct.unpack_from("<Q", data, brti + 0x70)
            n, = struct.unpack_from("<H", data, name_at)
            name = data[name_at + 2:name_at + 2 + n].decode("ascii")
            if mips < 1 or data[name_at + 2 + n] != 0:
                raise LookError("a texture with no levels, or a name that is not a string")
            offset, = struct.unpack_from("<Q", data, ptrs)
            out.append(dict(name=name, name_at=name_at, fmt=fmt, width=width, height=height, depth=depth, array=array, mips=mips, size=size,
                            offset=offset, brti=brti))
        return out
    except (struct.error, IndexError, UnicodeDecodeError) as e:
        raise LookError("not a BNTX this can read (%s)" % e)


def image_of(data, t):
    """the texture's image as the game keeps it in memory: the first level's offset, the whole size (every level), in the BRTD block"""
    at, size = t["offset"], t["size"]
    if not (0x10 < at and size > 0 and at + size <= len(data)) or data[at - 0x10:at - 0x0c] != b"BRTD":
        raise LookError("%s: its image is not inside the file's BRTD block" % t["name"])
    return data[at:at + size]


def ref_bit(name):
    """a one-name _DIC's node: the first set bit of the name, counted from the END of the string (the patricia trie's bit numbering:
    bit 0 is the last character's lowest bit, bit 8 the one before's, ...; the root's key is the empty string, all zero). Read in
    the player's files: it holds for all 20,667 textures of the game, each a BNTX of one name"""
    for i in range(len(name) - 1, -1, -1):
        c = name[i]
        if c:
            return 8 * (len(name) - 1 - i) + (c & -c).bit_length() - 1
    raise LookError("an empty name")


def rename_texture(data, old, new):
    """the BNTX of one texture with its name changed in place: the string, and the one-name string dictionary (_DIC) the texture is
    found by, whose node holds the first bit the name has. Everything else (every pointer, every offset) stays, as the name's
    length does. The dictionary node must be what this knows for the old name, or it is refused"""
    o, n = old.encode("ascii"), new.encode("ascii")
    if len(o) != len(n):
        raise LookError("a texture's new name must have the old one's length")
    ts = parse_bntx(data)
    if len(ts) != 1 or ts[0]["name"] != old:
        raise LookError("%s: not a BNTX of the one texture %s" % (old, old))
    if data.count(o) != 1:
        raise LookError("%s: the name is in the file more than once" % old)
    at = ts[0]["name_at"]
    dic, = struct.unpack_from("<Q", data, 0x38)
    if data[dic:dic + 4] != b"_DIC" or struct.unpack_from("<I", data, dic + 4)[0] != 1:
        raise LookError("%s: its string dictionary has more than the one name" % old)
    node = dic + 24   # (after the header and the root node)
    if struct.unpack_from("<IHHQ", data, node) != (ref_bit(o), 0, 1, at):
        raise LookError("%s: its string dictionary is not the one-name kind this knows" % old)
    out = bytearray(data)
    out[at + 2:at + 2 + len(n)] = n
    struct.pack_into("<IHHQ", out, node, ref_bit(n), 0, 1, at)
    return bytes(out)


def mark_texture(data):
    """the BNTX with its image's last byte flipped (the last block of the smallest level): its texels are then no longer any
    texture's the recipe table lists, whatever the name"""
    t, = parse_bntx(data)
    image_of(data, t)
    out = bytearray(data)
    out[t["offset"] + t["size"] - 1] ^= 1
    return bytes(out)


# ---------------------------------------------------------------------------------------------------------------- BFRES

def bfres_pool(data):
    """a model's string pool: [(address, bytes)] (u16 length, the characters, NUL, padded to 2). This game's BFRES (FRES version
    0.10.4, little-endian) has no _STR block header: the header's 0xd0 holds the pool's offset and 0xd8 its size, in this
    version, as every model of the game that has materials shows (tests read the whole pool exactly)"""
    try:
        if data[:8] != b"FRES    " or data[8:12] != b"\x00\x04\x0a\x00" or data[12:14] != b"\xff\xfe" or struct.unpack_from("<I", data, 0x1c)[0] != len(data):
            raise Skip("not a BFRES of the version this knows (FRES 0.10.4, whole)")
        start, = struct.unpack_from("<Q", data, 0xd0)
        size, = struct.unpack_from("<I", data, 0xd8)
        at, out = start, []
        if size == 0 or start + size > len(data):
            raise Skip("its string pool is not inside the file")
        while at < start + size:
            n, = struct.unpack_from("<H", data, at)
            if data[at + 2 + n] != 0:
                raise Skip("its string pool is not made of strings")
            out.append((at, bytes(data[at + 2:at + 2 + n])))
            at += (2 + n + 1 + 1) & ~1
        if at != start + size:
            raise Skip("its string pool does not end where it says")
        return out
    except (struct.error, IndexError):
        raise Skip("its string pool cannot be read")


def material_slots(data, pool_addresses):
    """the addresses of every material's texture-name pointers: each FMAT block ("FMAT", 1) has the address of its texture list at
    +0x20 and the number of textures at +0xa2; a list counts only when each of its pointers is a pool string"""
    slots, at = set(), data.find(b"FMAT\x01\x00\x00\x00")
    while at >= 0:
        if at % 8 == 0 and at + 0xa4 <= len(data):
            first, = struct.unpack_from("<Q", data, at + 0x20)
            count = data[at + 0xa2]
            if first % 8 == 0 and first + 8 * count <= len(data) and all(
                    struct.unpack_from("<Q", data, first + 8 * i)[0] in pool_addresses or struct.unpack_from("<Q", data, first + 8 * i)[0] == 0
                    for i in range(count)):
                slots.update(first + 8 * i for i in range(count))
        at = data.find(b"FMAT\x01\x00\x00\x00", at + 1)
    return slots


def pointers_to(data, address):
    """where the model holds this address as a 64-bit pointer (8-aligned, as every pointer of the format is)"""
    needle, out, at = struct.pack("<Q", address), [], 0
    at = data.find(needle)
    while at >= 0:
        if at % 8 == 0:
            out.append(at)
        at = data.find(needle, at + 1)
    return out


def rename_in_model(data, renames, recipe_names):
    """(the model with each shared texture's name changed in place, the old names changed). Skip, with the reason, when the model
    does not name a shared texture, names another texture of Link's (which has no private copy), or has the name anywhere but in
    a material's texture list: then it is left as the game has it"""
    pool = bfres_pool(data)
    addresses = {a for a, _ in pool}
    present = {s.decode("latin-1"): a for a, s in pool if s.decode("latin-1") in recipe_names}
    for name in sorted(present):
        if name not in renames:
            raise Skip("names %s, another texture of Link's, which has no private copy" % name)
    if not present:
        raise Skip("does not name %s" % " or ".join(sorted(renames)))
    slots, out = material_slots(data, addresses), bytearray(data)
    for name in sorted(present):
        refs = pointers_to(data, present[name])
        if not refs or any(p not in slots for p in refs):
            raise Skip("names %s where it is not a material's texture" % name)
        at, new = present[name], renames[name].encode("ascii")
        out[at + 2:at + 2 + len(new)] = new
    return bytes(out), sorted(present)


# ---------------------------------------------------------------------------------------------------------------- the size table

def restbl(table):
    """the game's resource size table (System/Resource/ResourceSizeTable.*.rsizetable.zs: "RESTBL", u32 version, u32 name field's
    size, u32 hashed entries, u32 named entries; each hashed one u32 CRC-32 of a file's path without .zs and u32 size, by CRC; each
    named one, for a path whose CRC another has, the path in the name field and its size): ({CRC: size}, {path: size})"""
    if table[:6] != b"RESTBL":
        raise LookError("the game's resource size table is not a RESTBL table")
    name, hashed, named = struct.unpack_from("<III", table, 10)
    if 22 + 8 * hashed + (name + 4) * named != len(table):
        raise LookError("the game's resource size table has the wrong length")
    h = dict(struct.unpack_from("<II", table, 22 + 8 * i) for i in range(hashed))
    at, n = 22 + 8 * hashed, {}
    for i in range(named):
        p = bytes(table[at:at + name]).split(b"\0")[0].decode("utf-8")
        n[p] = struct.unpack_from("<I", table, at + name)[0]
        at += name + 4
    return h, n


def game_table(romfs, dictionaries):
    """the game's size table: the first System/Resource/ResourceSizeTable.*.rsizetable.zs by name, as nx2/prompt_assets.py and
    host/prompts.c choose it"""
    folder = os.path.join(romfs, "System", "Resource")
    try:
        names = sorted(n for n in os.listdir(folder) if n.startswith("ResourceSizeTable.") and n.endswith(".rsizetable.zs"))
    except OSError as e:
        raise LookError("System/Resource cannot be read: %s" % (e.strerror or e))
    if not names:
        raise LookError("there is no System/Resource/ResourceSizeTable.*.rsizetable.zs: the game's resource size table")
    return restbl(read_zs(romfs, "System/Resource/" + names[0], dictionaries)[0])


def size_of(table, path):
    """the table's row for path (a RomFS path without .zs), or None"""
    h, n = table
    return n.get(path, h.get(zlib.crc32(path.encode())))


# ---------------------------------------------------------------------------------------------------------------- the build

def log(text):
    print("link look: " + text, flush=True)


def file_digest(path):
    try:
        with open(path, "rb") as f:
            return sha256(f.read())
    except FileNotFoundError:
        return None


def input_key(romfs, plan):
    """what the outputs are made from: this file and the plan, every game file read (their content's SHA-256: an input restored with
    its old time can still have changed) and the names that must be free"""
    with open(os.path.abspath(__file__), "rb") as f:
        source = sha256(f.read())
    files = ["Pack/ZsDic.pack.zs"]
    folder = os.path.join(romfs, "System", "Resource")
    try:
        files += ["System/Resource/" + n for n in sorted(os.listdir(folder)) if n.startswith("ResourceSizeTable.") and n.endswith(".rsizetable.zs")]
    except OSError:
        pass
    files += ["Tex/%s.bntx.zs" % n for n in plan.tunic] + ["Tex/%s.bntx.zs" % n for n in sorted(plan.renames.values())]
    files += ["Model/%s.bfres.zs" % m for m in plan.copied]
    return {"source": source, "plan": [list(plan.tunic), [[o, n] for o, n in sorted(plan.renames.items())], list(plan.copied), list(plan.link_own)],
            "inputs": {rel: file_digest(os.path.join(romfs, rel)) for rel in files}}


def outputs_now(out):
    """{path: SHA-256} of every file this makes that is in the game folder now, except the stamp"""
    found = {}
    for rel in (RECIPES, SIZES):
        d = file_digest(os.path.join(out, rel))
        if d:
            found[rel] = d
    top = os.path.join(out, "mods", MOD)
    for folder, _, names in os.walk(top):
        for n in names:
            rel = os.path.relpath(os.path.join(folder, n), out).replace(os.sep, "/")
            found[rel] = file_digest(os.path.join(folder, n))
    return found


def stamp_says_unchanged(out, key):
    try:
        with open(os.path.join(out, STAMP), encoding="utf-8") as f:
            note = json.load(f)
        return note.get("key") == key and note.get("outputs") == outputs_now(out) and bool(note.get("outputs"))
    except (OSError, ValueError, AttributeError):
        return False


def build(romfs, plan):
    """(the recipe table's text, the size table rows' text or None, {path under the mod's romfs: bytes}, the summary line's numbers)
    from the player's files, nothing written"""
    dictionaries = zs_dictionaries(romfs)
    table = game_table(romfs, dictionaries)
    recipes, originals = [], {}
    for name in plan.tunic:
        rel = "Tex/%s.bntx.zs" % name
        if not os.path.isfile(os.path.join(romfs, rel)):
            log("%s: left out (not in this game's files)" % name)
            continue
        try:
            data, _ = read_zs(romfs, rel, dictionaries)
            ts = parse_bntx(data)
            if len(ts) != 1 or ts[0]["name"] != name:
                raise LookError("%s does not hold the one texture %s" % (rel, name))
            t = ts[0]
            image = image_of(data, t)
            fmt = paint_format(t["fmt"])
            if fmt is None:
                raise LookError("format %#x: the paint code does not recolour it" % t["fmt"])
            if t["array"] > 1 or t["depth"] > 1 or not t["width"] or not t["height"]:
                raise LookError("not a plain 2D image")
        except LookError as e:
            log("%s: left out (%s)" % (name, e))
            continue
        recipes.append((xxh64(image), t["size"], t["width"], t["height"], fmt, name))
        originals[name] = data
    if not recipes:
        raise LookError("none of Link's tunic textures could be read in this game's files, so there is nothing to recolour (another game "
                        "version, or a changed Tex folder)")
    recipe_names = {r[5] for r in recipes}
    hashes = {r[0] for r in recipes}
    text = RECIPES_HEAD + "\n# made by the builder (nx2/link_look_assets.py) from your own game files: they stay on this PC\n"
    text += "".join("%s %016x %d %d %d %s %d %s\n" % (PART, h, size, w, hh, fmt, TUNIC_TONES, name) for h, size, w, hh, fmt, name in recipes)

    renames = {old: new for old, new in plan.renames.items() if old in recipe_names}
    models, used = {}, set()
    for model in plan.copied:
        rel = "Model/%s.bfres.zs" % model
        if not os.path.isfile(os.path.join(romfs, rel)):
            log("%s: left as the game has it (not in this game's files)" % model)
            continue
        data, dict_id = read_zs(romfs, rel, dictionaries)
        try:
            copy, renamed = rename_in_model(data, renames, recipe_names)
        except Skip as e:
            log("%s: left as the game has it (%s)" % (model, e))
            continue
        models["Model/%s.bfres.zs" % model] = zs(copy, dict_id, dictionaries, rel)
        used.update(renamed)
    textures, rows = {}, []
    for old in sorted(used):
        new, path = renames[old], "Tex/%s.bntx" % renames[old]
        if os.path.exists(os.path.join(romfs, path + ".zs")) or size_of(table, path) is not None:
            raise LookError("%s is in the game's files already: the private name for %s is not free" % (path, old))
        row = size_of(table, "Tex/%s.bntx" % old)
        if row is None:
            raise LookError("the game's resource size table has no row for Tex/%s.bntx" % old)
        copy = mark_texture(rename_texture(originals[old], old, new))
        t, = parse_bntx(copy)
        if t["name"] != new or xxh64(image_of(copy, t)) in hashes or t["name"] in recipe_names:
            raise LookError("the private copy of %s is still one of Link's textures" % old)
        textures["Tex/%s.bntx.zs" % new] = zs(copy, 0, dictionaries, path)
        rows.append((path, row))
    files = dict(models, **textures)
    sizes = None
    if rows:
        sizes = ("# size table rows for the private copies of Link's textures (nx2/link_look_assets.py): path size, the row of the game's own file;\n"
                 "# nx2/prompt_assets.py --extra-sizes puts them into prompts/rsizetable.zs, which host/prompts.c serves or merges into a mod's table\n")
        sizes += "".join("%s %d\n" % r for r in sorted(rows))
    return text, sizes, files, (len(recipes), len(models), len(textures))


def write_atomic(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def remove_file(path):
    try:
        os.remove(path)
    except FileNotFoundError:
        pass


def write_mod(out, files):
    """the mod folder, whole or not at all: made beside the old one under a name host/mods.c skips (a leading dot), then swapped in. With
    no files, the old one goes"""
    mods = os.path.join(out, "mods")
    final, staging, old = (os.path.join(mods, n) for n in (MOD, "." + MOD + ".new", "." + MOD + ".old"))
    for d in (staging, old):
        shutil.rmtree(d, ignore_errors=True)
    if not files:
        shutil.rmtree(final, ignore_errors=True)
        return
    for rel, data in sorted(files.items()):
        write_atomic(os.path.join(staging, "romfs", *rel.split("/")), data)
    if os.path.isdir(final):
        os.rename(final, old)
    os.rename(staging, final)
    shutil.rmtree(old, ignore_errors=True)


def clean(out):
    """everything this makes, gone (and an interrupted build's leftovers): the game then has the game's own colours"""
    for rel in (RECIPES, SIZES, STAMP):
        remove_file(os.path.join(out, rel))
        remove_file(os.path.join(out, rel + ".tmp"))
    for n in (MOD, "." + MOD + ".new", "." + MOD + ".old"):
        shutil.rmtree(os.path.join(out, "mods", n), ignore_errors=True)
    try:
        os.rmdir(os.path.join(out, "look"))
    except OSError:
        pass


def make(romfs, out, plan=DEFAULT_PLAN, force=False):
    """Link's colours' files into the game folder out, from the RomFS: {"recipes", "models", "textures", "bytes", "unchanged"}.
    LookError when this RomFS is not one it knows (the reason in the message); nothing is written into the RomFS"""
    plan.check()
    romfs, out = os.path.abspath(romfs), os.path.abspath(out)
    key = input_key(romfs, plan)
    if not force and stamp_says_unchanged(out, key):
        with open(os.path.join(out, STAMP), encoding="utf-8") as f:
            note = json.load(f)
        log("unchanged, kept")
        return dict(note["summary"], unchanged=True)
    text, sizes, files, (nr, nm, nt) = build(romfs, plan)
    outputs = {RECIPES: sha256(text.encode("utf-8"))}
    if sizes:
        outputs[SIZES] = sha256(sizes.encode("utf-8"))
    outputs.update({"mods/%s/romfs/%s" % (MOD, rel): sha256(data) for rel, data in files.items()})
    total = sum(len(d) for d in files.values())
    summary = {"recipes": nr, "models": nm, "textures": nt, "bytes": total}
    remove_file(os.path.join(out, STAMP))   # (an interrupted write must not leave the old stamp over new files)
    write_mod(out, files)
    if sizes:
        write_atomic(os.path.join(out, SIZES), sizes.encode("utf-8"))
    else:
        remove_file(os.path.join(out, SIZES))
    write_atomic(os.path.join(out, RECIPES), text.encode("utf-8"))
    write_atomic(os.path.join(out, STAMP), (json.dumps({"key": key, "outputs": outputs, "summary": summary}, sort_keys=True, indent=1) + "\n").encode("utf-8"))
    log("%d recipes, %d model copies and %d texture copies (%d bytes)" % (nr, nm, nt, total))
    return dict(summary, unchanged=False)


def main(argv=None, plan=None):
    """0 when made (or unchanged); 1 when left out, the reason said and nothing left behind. Never raises: this feature is optional,
    and a build goes on without it"""
    ap = argparse.ArgumentParser(description="Link's colours: the recipe table and the private copies, from your own RomFS")
    ap.add_argument("--romfs", required=True)
    ap.add_argument("--out", required=True, help="the game folder")
    ap.add_argument("--force", action="store_true", help="make everything again even if the stamp says it is current")
    try:
        a = ap.parse_args(argv)
    except SystemExit as e:
        return e.code if isinstance(e.code, int) and e.code else 2
    try:
        make(a.romfs, a.out, plan or DEFAULT_PLAN, force=a.force)
        return 0
    except LookError as e:
        log("left out: %s" % e)
    except BaseException as e:   # noqa: a bug or a full disk is the same here: the game keeps its own colours
        if isinstance(e, KeyboardInterrupt):
            raise
        log("failed: %s: %s" % (type(e).__name__, e))
        print(traceback.format_exc(), file=sys.stderr, flush=True)
    try:
        clean(os.path.abspath(a.out))
    except Exception as e:   # noqa
        log("could not remove what an earlier build made: %s" % e)
    return 1


if __name__ == "__main__":
    sys.exit(main())
