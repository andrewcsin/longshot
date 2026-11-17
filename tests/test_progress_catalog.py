"""The Progress editor's engine (gpu/vk/game_files.h, game_byml.h, progress_catalog.h, progress_editor.h) compiled with the vendored
zstd decoder and run on a game of this test's own making: no game file, flag name, placement or save of the real game is read or
named here (the names below are invented; the rules the engine reads them by are the rules it reads the real game by).

This file makes the game's files: BYML of both byte orders (string-keyed dictionaries, arrays, every scalar, and the engine's hash
dictionaries with 32- and 64-bit keys), SARC archives, zstd frames (raw blocks, with a dictionary id when the frame is to name
one) and a zstd dictionary of its own, a romfs folder of them (a flag list, placements in two ages, a dream world, area
parameters, start places, the pouch table, the quests, a text archive), and tests/test_progress_catalog.cpp runs the engine on it:
the readers (a missing file, a truncated one, a wrong dictionary id, every byte of a BYML cut short or damaged), the catalogue
(areas of both ages with a shared id counted once, a chest the flag list does not declare left out, Gold Skulltulas and heart
pieces as keys, the counters, a dungeon's members found by candidate names, hearts, rupee caps, starts, the bosses) and the editor
on a fake flag access (have and of after a read, one toggle, Set all, Clear all, the counter fix, a boss's end set in one batch and
its refusals, hearts through the pouch, rupees against the wallet, travel, a batch still being applied, no save loaded) and that
the editor says Failed, with a reason, for a game folder without the files.

    python -I -B tests/test_progress_catalog.py [--cxx g++] [--sanitize | --tsan]
"""
import argparse
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
ZSTD = ROOT / "third_party/zstd/lib"
SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
           "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
           "decompress/zstd_decompress_block.c"]


# ------------------------------------------------------------------------------------------------------------------ hashes
def murmur3(text, seed=0):
    """MurmurHash3 (x86, 32 bits): the hash the game names its flags by"""
    data = text.encode()
    c1, c2, h = 0xCC9E2D51, 0x1B873593, seed
    n = len(data) // 4
    for (k,) in struct.iter_unpack("<I", data[:n * 4]):
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        h ^= (k * c2) & 0xFFFFFFFF
        h = ((h << 13) | (h >> 19)) & 0xFFFFFFFF
        h = (h * 5 + 0xE6546B64) & 0xFFFFFFFF
    tail, k = data[n * 4:], 0
    for i in reversed(range(len(tail))):
        k ^= tail[i] << (8 * i)
    if tail:
        k = (k * c1) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        h ^= (k * c2) & 0xFFFFFFFF
    h ^= len(data)
    h ^= h >> 16
    h = (h * 0x85EBCA6B) & 0xFFFFFFFF
    h ^= h >> 13
    h = (h * 0xC2B2AE35) & 0xFFFFFFFF
    return h ^ (h >> 16)


# ------------------------------------------------------------------------------------------------------------------- BYML
class I32(int): pass
class U32(int): pass
class I64(int): pass
class U64(int): pass
class F32(float): pass
class F64(float): pass


class Hash32(dict):
    """a hash-keyed dictionary with 32-bit keys (type 0x20)"""


class Hash64(dict):
    """a hash-keyed dictionary with 64-bit keys (type 0x21)"""


def byml(root, little=True, version=3):
    """A BYML file of root: dict (string keys), list, Hash32, Hash64, str, bool, I32, U32, I64, U64, F32, F64 or None"""
    e = "<" if little else ">"
    keys, strs = set(), set()

    def scan(v):
        if isinstance(v, (Hash32, Hash64)):
            for x in v.values():
                scan(x)
        elif isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                scan(x)
        elif isinstance(v, list):
            for x in v:
                scan(x)
        elif isinstance(v, str):
            strs.add(v)
    scan(root)
    keys, strs = sorted(keys), sorted(strs)
    kidx, sidx = {k: i for i, k in enumerate(keys)}, {s: i for i, s in enumerate(strs)}
    buf = bytearray(16)

    def head(t, n):
        return bytes([t]) + n.to_bytes(3, "little" if little else "big")

    def w32(at, v):
        buf[at:at + 4] = struct.pack(e + "I", v & 0xFFFFFFFF)

    def pool(items, t):
        out = bytearray(head(t, len(items)))
        off = 4 + 4 * (len(items) + 1)
        offs = []
        for s in items:
            offs.append(off)
            off += len(s.encode()) + 1
        offs.append(off)
        out += b"".join(struct.pack(e + "I", o) for o in offs)
        for s in items:
            out += s.encode() + b"\0"
        return out

    def align():
        while len(buf) % 4:
            buf.append(0)

    def emit(v):
        """(file type, word) of a value, writing what it refers to"""
        if v is None:
            return 0xFF, 0
        if isinstance(v, bool):
            return 0xD0, int(v)
        if isinstance(v, I32):
            return 0xD1, v & 0xFFFFFFFF
        if isinstance(v, F32):
            return 0xD2, struct.unpack(e + "I", struct.pack(e + "f", v))[0]
        if isinstance(v, U32):
            return 0xD3, int(v)
        if isinstance(v, (I64, U64, F64)):
            align()
            at = len(buf)
            buf.extend(struct.pack(e + ("q" if isinstance(v, I64) else "Q" if isinstance(v, U64) else "d"), v))
            return {I64: 0xD4, U64: 0xD5, F64: 0xD6}[type(v)], at
        if isinstance(v, str):
            return 0xA0, sidx[v]
        if isinstance(v, (Hash32, Hash64)):
            wide = isinstance(v, Hash64)
            items = sorted(v.items())
            align()
            at = len(buf)
            width = 12 if wide else 8
            buf.extend(head(0x21 if wide else 0x20, len(items)) + bytes(width * len(items) + len(items)))
            for i, (k, x) in enumerate(items):
                t, w = emit(x)
                p = at + 4 + width * i
                buf[p:p + (8 if wide else 4)] = struct.pack(e + ("Q" if wide else "I"), k)
                w32(p + (8 if wide else 4), w)
                buf[at + 4 + width * len(items) + i] = t
            return (0x21 if wide else 0x20), at
        if isinstance(v, dict):
            items = sorted(v.items(), key=lambda kv: kidx[kv[0]])
            align()
            at = len(buf)
            buf.extend(head(0xC1, len(items)) + bytes(8 * len(items)))
            for i, (k, x) in enumerate(items):
                t, w = emit(x)
                p = at + 4 + 8 * i
                buf[p:p + 3] = kidx[k].to_bytes(3, "little" if little else "big")
                buf[p + 3] = t
                w32(p + 4, w)
            return 0xC1, at
        if isinstance(v, list):
            align()
            at = len(buf)
            n = len(v)
            pad = (n + 3) & ~3
            buf.extend(head(0xC0, n) + bytes(pad + 4 * n))
            for i, x in enumerate(v):
                t, w = emit(x)
                buf[at + 4 + i] = t
                w32(at + 4 + pad + 4 * i, w)
            return 0xC0, at
        raise TypeError("not a BYML value: %r" % (v,))
    key_at = len(buf)
    buf.extend(pool(keys, 0xC2) if keys else b"")
    align()
    str_at = len(buf)
    buf.extend(pool(strs, 0xC2) if strs else b"")
    align()
    _, root_at = emit(root)
    magic = b"YB" if little else b"BY"
    buf[0:16] = magic + struct.pack(e + "HIII", version, key_at if keys else 0, str_at if strs else 0, root_at)
    return bytes(buf)


# ------------------------------------------------------------------------------------------------------------------ SARC
def sarc(files):
    """A little-endian SARC archive of {name: bytes}"""
    names = bytearray()
    nodes = []
    data = bytearray()
    for name, content in files.items():
        nodes.append((len(names) // 4, len(data), len(data) + len(content)))
        names += name.encode() + b"\0"
        while len(names) % 4:
            names.append(0)
        data += content
        while len(data) % 4:
            data.append(0)
    header, sfat = 0x14, 12 + 16 * len(nodes)
    data_at = header + sfat + 8 + len(names)
    out = bytearray(b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, data_at + len(data), data_at, 0x100, 0))
    out += b"SFAT" + struct.pack("<HHI", 0x0C, len(nodes), 0x65)
    for name_off, a, b in nodes:
        out += struct.pack("<IIII", 0, 0x01000000 | name_off, a, b)
    out += b"SFNT" + struct.pack("<HH", 8, 0) + names + data
    return bytes(out)


# ------------------------------------------------------------------------------------------------------------------- zstd
def zframe(data, dict_id=0):
    """A zstd frame of raw blocks, its content size in its header (single segment), naming a dictionary when dict_id is not 0"""
    frame = struct.pack("<I", 0xFD2FB528)
    frame += bytes([0xA0 | (3 if dict_id else 0)])      # (content size in 4 bytes, single segment, a 4-byte dictionary id or none)
    if dict_id:
        frame += struct.pack("<I", dict_id)
    frame += struct.pack("<I", len(data))
    at = 0
    while True:
        n = min(len(data) - at, 100000)
        last = at + n >= len(data)
        frame += struct.pack("<I", (1 if last else 0) | (n << 3))[:3] + data[at:at + n]
        at += n
        if last:
            return frame


def zdict(dict_id, content):
    """A zstd dictionary of the format the decoder reads: magic, id, a Huffman table of two symbols, three one-symbol FSE
    tables (offset, match length, literal length), the three repeat offsets, then the content"""
    return (struct.pack("<II", 0xEC30A437, dict_id) + bytes([0x80, 0x10]) + bytes([0xF0, 0x03]) * 3 + struct.pack("<III", 1, 4, 8)
            + content)


# -------------------------------------------------------------------------------------------------------------------- MSBT
TAG = "\x0e" + "\x00\x00" + "\x00\x00" + "\x02\x00" + "\x00\x00"   # (a control tag: 7 bytes, then 2 parameter bytes)


def msbt(labels):
    """An MSBT file in UTF-8, little endian: {label: text}; a text may hold \\x0e tags (group, type, size 2, 2 parameter bytes)"""
    names = list(labels)
    # (one group, its entries from offset 12 of the body: each a length, the label, its text's index)
    entries = b"".join(bytes([len(n)]) + n.encode() + struct.pack("<I", i) for i, n in enumerate(names))
    lbl = struct.pack("<I", 1) + struct.pack("<II", len(names), 12) + entries
    texts = [labels[n].encode() + b"\0" for n in names]
    offs, off = [], 4 + 4 * len(names)
    for t in texts:
        offs.append(off)
        off += len(t)
    txt = struct.pack("<I", len(names)) + b"".join(struct.pack("<I", o) for o in offs) + b"".join(texts)

    def section(tag, body):
        s = tag + struct.pack("<I", len(body)) + bytes(8) + body
        return s + b"\xab" * (-len(s) % 16)
    sections = section(b"LBL1", lbl) + section(b"TXT2", txt)
    head = b"MsgStdBn" + b"\xff\xfe\x00\x00\x00\x03" + struct.pack("<H", 2) + b"\x00\x00" + struct.pack("<I", 0x20 + len(sections))
    return head.ljust(0x20, b"\0") + sections


# ------------------------------------------------------------------------------------------------------------------- the game
def pid(n):
    """A placement's id: a 64-bit number with its high bit set, so that nothing may read it as a signed one"""
    return 0xA000000000000000 + n * 0x100000001


FRAME_DICT = {"zs": 11, "bcett": 12, "other": 13}   # (the ids of the pack's three dictionaries)
ONES = I32(1)


def entry32(name, kind="Bool", default=False, reset=8, **more):
    e = {"Hash": U32(murmur3(name)), "ResetTypeValue": I32(reset), "SaveFileIndex": I32(0)}
    if kind != "Bool64bitKey":
        e["DefaultValue"] = default if kind == "Bool" else I32(default) if kind == "Int" else default
    e.update(more)
    return e


def actor(gy, n, at=(0.0, 0.0, 0.0), dyn=None, links=None):
    a = {"Gyaml": gy, "Hash": U64(pid(n)), "Phive": {"Placement": {"ID": U64(pid(n))}}, "SRTHash": U32(n),
         "Translate": [F32(c) for c in at]}
    if dyn:
        a["Dynamic"] = dyn
    if links:
        a["Links"] = [{"Dst": U64(pid(d)), "Gyaml": "Reference", "Name": "Reference", "Src": U64(pid(n))} for d in links]
    return a


# the placements: banc -> (folder, [(dynamic file's actors), (static file's actors)])
def world():
    """The test game: (placements by banc, the flags the game declares, ...) as plain data, shared by the files and world.h"""
    w = {}
    # ids: chests 1..., skulltulas 100..., pieces 200..., anchors 300..., containers 400..., keys 500..., bosses 600...
    chest = lambda n, at, drop=None, room=None, gy="Obj_TBox_A_01": actor(
        gy, n, at, dict(([("Drop__DropActor", drop)] if drop else []) + ([("DefaultDungeonRoomIndex", I32(room))] if room is not None else [])))
    w["Meadow_Child"] = ("Meadow", [
        [chest(1, (10.4, 2.0, -3.6), "TBox_Rupee_Blue", 3), chest(2, (-5.0, 1.0, 7.0), "Item_Thing_Unlabeled"),
         chest(3, (1.0, 1.0, 1.0), "TBox_Rupee_Red"),                       # (the flag list does not declare it)
         chest(4, (20.0, 0.0, 0.0), "TBox_Rupee_Green", None, "Obj_TBox_A_01_NoBake"),
         actor("Enemy_Skulltula_Gold", 100, (30.2, 4.0, 9.9)), actor("Enemy_Skulltula_Gold", 101, (2.0, 4.0, 9.9)),
         actor("Enemy_Skulltula_Gold", 102, (3.0, 4.0, 9.9)),                  # (its key is not declared)
         actor("Land_Meadow_Rock", 900, (0, 0, 0)), actor("Obj_HrlCity_Shop_TBox_A_01", 901, (0, 0, 0)),
         actor("Enemy_Skulltula_Gold_Dictionary", 902, (0, 0, 0))],
        [actor("Obj_Heart_Piece", 200, (1.0, 1.0, 1.0)), actor("HeartPieceAnchor", 300, (1.0, 1.0, 1.0), links=[200]),
         actor("HeartPieceAnchor", 301, (5.0, 1.0, 1.0), dyn={"HeartPieceAnchor_GameDataPath": "Meadow_Scrub_HeartPiece_01"}),
         actor("HeartPieceAnchor", 302, (6.0, 1.0, 1.0), links=[2]),            # (a chest's heart piece)
         actor("HeartPieceAnchor", 303, (7.0, 1.0, 1.0), links=[901]),          # (it names nothing the game keeps)
         actor("Enemy_DungeonBoss_Gale", 650, (0, 0, 0))]])
    w["Meadow_Adult"] = ("Meadow", [
        [chest(1, (10.4, 2.0, -3.6), "TBox_Rupee_Blue", 3), chest(5, (0.0, 0.0, 0.0), "TBox_Rupee_Purple"),
         actor("Enemy_Skulltula_Gold", 100, (30.2, 4.0, 9.9)), actor("Enemy_Skulltula_Gold", 103, (40.0, 4.0, 9.9))],
        [actor("Obj_Heart_Piece", 200, (1.0, 1.0, 1.0)), actor("HeartPieceAnchor", 300, (1.0, 1.0, 1.0), links=[200]),
         actor("HeartPieceAnchor", 304, (8.0, 1.0, 1.0), dyn={"HeartPieceAnchor_GameDataPath": "Meadow_Undeclared_Path"})]])
    w["Meadow_Adult_Alternative"] = ("Meadow", [[chest(6, (3.0, 3.0, 3.0))], []])
    w["Cave"] = ("Cave", [
        [chest(7, (0.0, 0.0, 1.0), "Item_Dungeon_Map", 1), chest(8, (0.0, 0.0, 2.0), "Item_Dungeon_Compass", 1),
         chest(9, (0.0, 0.0, 3.0), "Item_Dungeon_BossKey", 2), chest(10, (0.0, 0.0, 4.0), "Item_Dungeon_SmallKey", 2),
         chest(11, (0.0, 0.0, 5.0), "Item_Dungeon_SmallKey", 3),
         actor("Obj_Dungeon_SmallKey", 500, (0, 0, 0)), actor("Obj_Dungeon_SmallKey_Named_01", 501, (0, 0, 0)),
         actor("Obj_Dungeon_SmallKey_Named_01", 502, (0, 0, 0)),               # (the same key placed twice: one)
         actor("Enemy_Skulltula_Gold", 104, (9.0, 9.0, 9.0))],
        [actor("Obj_Heart_Container", 400, (0, 0, 0)), actor("Enemy_DungeonBoss_Zorb", 600, (0, 0, 0)),
         actor("Enemy_DungeonBoss_Zorb_Part", 601, (0, 0, 0)), actor("Enemy_DungeonBoss_Koume", 602, (0, 0, 0)),
         actor("Enemy_DungeonBoss_Mute", 603, (0, 0, 0))]])
    w["Hollow_Child"] = ("Hollow", [[chest(13, (0, 0, 0))], [actor("Enemy_DungeonBoss_Plain", 651, (0, 0, 0))]])
    w["Plains_Child"] = ("Plains", [[chest(1000 + i, (float(i), 0.0, 0.0)) for i in range(PLAINS)], []])
    w["ZorbStage"] = ("DreamWorld", [[chest(12, (0, 0, 0), "TBox_Rupee_Gold"), actor("Enemy_DungeonBoss_Zorb", 610, (0, 0, 0))], []])
    return w


PLAINS = 1100   # (a big area: its Set all is more ops than one batch holds)
DECLARED_CHESTS = (1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12) + tuple(range(1000, 1000 + PLAINS))
KEYS = (100, 101, 103, 104, 200, 400)
BOSS_NAMES = ("Zorb", "Gale", "Plain", "Koume")   # (the kill counters the game declares; Mute has none)


def romfs(root):
    """Write the test game as a romfs folder under root; returns what world.h says"""
    root = Path(root)

    def put(rel, data):
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)

    zsdic = {name: zdict(i, bytes(range(16 + i, 48 + i))) for name, i in FRAME_DICT.items()}
    put("Pack/ZsDic.pack.zs", zframe(sarc({"zs.zsdic": zsdic["zs"], "bcett.byml.zsdic": zsdic["bcett"], "pack.zsdic": zsdic["other"],
                                           "raw.zsdic": b"a dictionary of raw content",
                                           "notes.txt": b"not a dictionary"})))
    # the flag list
    flags = {"Bool": [], "Int": [], "Enum": [], "Struct": [], "Bool64bitKey": []}
    for n in DECLARED_CHESTS:
        flags["Bool"].append(entry32("IsTreasureBoxOpen.%d" % pid(n)))
    flags["Bool"] += [entry32("Meadow_Scrub_HeartPiece_01"), entry32("Zorb_Proof"), entry32("Zorb_Outro"), entry32("Zorb_Member"),
                      entry32("Zorb_Appear", default=True), entry32("Gale_Proof"),
                      entry32("IsGet.Item_Wallet_Small"), entry32("IsGet.Item_Wallet_Medium"), entry32("IsGet.Item_Wallet_Large"),
                      entry32("Unrelated_Flag", reset=1)]
    members = {"IsGetMap": "Bool", "IsGetCompass": "Bool", "IsGetBossKey": "Bool"}
    for m in members:
        flags["Bool"].append(entry32("DungeonInfo.Cave." + m))
    flags["Int"] += [entry32("DungeonInfo.Cave.SmallKeyNum", "Int", 0), entry32("DungeonInfo.Cave.SmallKeyTotalNum", "Int", 0),
                     entry32("PlayerStatus.MaxLife", "Int", 12), entry32("PlayerStatus.Life", "Int", 12),
                     entry32("PlayerStatus.CurrentRupee", "Int", 0), entry32("PouchData.Item_Token_Gold.StockNum", "Int", 0),
                     entry32("PouchData.Obj_Heart_Piece.StockNum", "Int", 0)]
    for b in BOSS_NAMES:
        flags["Int"].append(entry32("DefeatedEnemyNum.Enemy_DungeonBoss_" + b, "Int", 0))
    steps = {"Step_Main_Quest": ["NotReady", "Ready", "Talk", "Fetch", "Complete"], "Step_SubEvent_Side_Quest": ["NotReady", "Ready", "Done"],
             "Step_Zorb_Quest": ["NotReady", "Ready", "Fight", "Win", "Leave", "Complete"], "Step_Mini_Game": ["NotReady", "Ready", "Playing"]}
    for name, values in steps.items():
        flags["Enum"].append(entry32(name, "Enum", U32(murmur3(values[0])), RawValues=values))
    flags["Struct"].append({"Hash": U32(murmur3("DungeonInfo.Cave")), "ResetTypeValue": I32(0), "SaveFileIndex": I32(-1),
                            "DefaultValue": [{"Hash": U32(murmur3(m)), "Value": U32(murmur3("DungeonInfo.Cave." + m))}
                                             for m in ("IsGetMap", "IsGetCompass", "IsGetBossKey", "SmallKeyNum", "SmallKeyTotalNum")]})
    flags["Struct"].append({"Hash": U32(murmur3("DungeonInfo.Hollow")), "ResetTypeValue": I32(0), "SaveFileIndex": I32(-1),
                            "DefaultValue": []})
    for n in KEYS:
        flags["Bool64bitKey"].append({"Hash": U64(pid(n)), "ResetTypeValue": I32(24), "SaveFileIndex": I32(0)})
    put("GameData/GameDataList.Product.110.byml.zs", zframe(byml({"Data": flags}), 0))
    put("GameData/GameDataList.Product.110.revision.txt", b"110\n")
    # the placements
    folders = {}
    for banc, (folder, (dynamic, static)) in world().items():
        folders[banc] = folder
        put("Banc/%s/%s_Dynamic.bcett.byml.zs" % (folder, banc), zframe(byml({"Actors": dynamic}), FRAME_DICT["bcett"]))
        put("Banc/%s/%s_Static.bcett.byml.zs" % (folder, banc), zframe(byml({"Actors": static}, little=False), FRAME_DICT["bcett"]))
    area_index = {"Meadow_Child": 3, "Meadow_Adult": 3, "Meadow_Adult_Alternative": 3, "Cave": 2, "Hollow_Child": 4, "Plains_Child": 5, "ZorbStage": 0}
    for banc, index in area_index.items():
        put("Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % banc, byml({"AreaIndex": I32(index), "Banc": {"Main": "Work/x.json"},
                                                                                 "IsChildWhenChangeBanc": banc.endswith("Child")}))
    start = lambda x: {"Rot": [F32(0), F32(0), F32(0)], "Trans": [F32(x), F32(0), F32(0)]}
    put("Banc/BancBasedResource/StartPos.byml.zs", zframe(byml({
        "Meadow_Child": {"": start(1), "FromCave": start(2), "Zeta": start(3)}, "Meadow_Adult": {"": start(4)},
        "Cave": {"": start(5), "Boss": start(6)}, "Hollow_Child": {"": start(7)}, "ZorbStage": {"Arena": start(8)},
        "Nowhere_Child": {"": start(9)}}), 0))
    # the pouch: the wallets, the tokens, the heart rows
    rows = [{"__RowId": "Item_Wallet_Small", "AfterExpansionMaxNum": I32(200), "MaxNumGameData": "Rupee", "PouchSpecialDeal": "None"},
            {"__RowId": "Item_Wallet_Medium", "AfterExpansionMaxNum": I32(500), "MaxNumGameData": "Rupee", "PouchSpecialDeal": "None"},
            {"__RowId": "Item_Wallet_Large", "AfterExpansionMaxNum": I32(1000), "MaxNumGameData": "Rupee", "PouchSpecialDeal": "None"},
            {"__RowId": "Item_Quiver_Small", "AfterExpansionMaxNum": I32(30), "MaxNumGameData": "Arrow", "PouchSpecialDeal": "None"},
            {"__RowId": "Obj_Token_Gold", "FixedMaxNum": I32(100), "PouchSpecialDeal": "TokenGold"},
            {"__RowId": "Item_Token_Gold", "FixedMaxNum": I32(100), "PouchSpecialDeal": "TokenGold"},
            {"__RowId": "Obj_Heart_Piece", "PouchSpecialDeal": "HeartPiece"}, {"__RowId": "Obj_Heart_Piece_Other", "PouchSpecialDeal": "HeartPiece"},
            {"__RowId": "Obj_Heart_Container", "PouchSpecialDeal": "HeartContainer"}]
    put("RSDB/PouchActorInfo.Product.111.rstbl.byml.zs", zframe(byml(rows), FRAME_DICT["other"]))
    main, sub = U32(murmur3("Main")), U32(murmur3("Sub"))
    step = lambda *names: [{"Name": n, "IsBossBattle": False} for n in names]
    challenge = lambda name, cat, st: {"__RowId": "Work/Challenge/%s.game__challenge__Challenge.gyml" % name, "Category": cat, "Steps": st}
    put("RSDB/Challenge.Product.111.rstbl.byml.zs", zframe(byml([
        challenge("Main_Quest", main, step("Ready", "Talk", "Fetch")), challenge("SubEvent_Side_Quest", sub, step("Ready", "Done")),
        challenge("Zorb_Quest", main, step("Ready", "Fight", "Win", "Leave")), challenge("Mini_Game", U32(5), step("Ready", "Playing")),
        challenge("Orphan_Quest", main, step("Ready"))]), FRAME_DICT["other"]))
    # the text archive: a name for some of what the game places
    put("Mals/USen.Product.110.sarc.zs", zframe(sarc({
        "ActorMsg/PouchContent.msbt": msbt({"Item_Dungeon_Map_Name": "Dungeon " + TAG + "Map",
                                            "Item_Dungeon_Compass_Name": "Compass"}),
        "ActorMsg/Enemy.msbt": msbt({"Enemy_DungeonBoss_Zorb_Name": "Zorb the Terrible"})}), FRAME_DICT["zs"]))
    put("Plain/plain.bin", b"plain")
    put("Samples/empty.zs", b"")
    put("Samples/text.zs", zframe(b"not a dictionary frame"))
    put("Samples/named.zs", zframe(b"named a dictionary the pack has", FRAME_DICT["other"]))
    put("Samples/unknown.zs", zframe(b"named a dictionary the pack does not have", 99))
    put("Samples/cut.zs", zframe(b"cut short in its block")[:-4])
    put("Samples/garbage.zs", b"\x01\x02\x03 this is no zstd frame")
    put("Samples/two.sarc", sarc({"a/one.txt": b"first file", "b.bin": bytes(range(40))}))
    value = {"bool": True, "int": I32(-5), "uint": U32(4000000000), "int64": I64(-(1 << 40)), "uint64": U64(0xFEDCBA9876543210),
             "float": F32(1.5), "double": F64(-2.25), "null": None, "text": "hello", "list": [I32(1), "two", [U32(3)], {"k": True}],
             "dict": {"b": I32(2), "a": I32(1)}, "empty list": [], "empty dict": {},
             "hash32": Hash32({7: I32(70), 0xFFFFFFFF: "last", 3: [I32(30)]}),
             "hash64": Hash64({1 << 40: I32(1), 0xFEDCBA9876543210: "big", 5: None})}
    put("Samples/le.byml", byml(value, True))
    put("Samples/be.byml", byml(value, False))
    return folders


def header(path):
    """world.h: what the C++ test needs to know of the world it runs on"""
    ids = {"C%d" % n: pid(n) for n in range(1, 14)}
    ids.update({"S%d" % n: pid(n) for n in (100, 101, 102, 103, 104)})
    ids.update({"P200": pid(200), "A300": pid(300), "H400": pid(400)})
    lines = ["// generated by tests/test_progress_catalog.py: ids of the test game's placements", "#pragma once", "#include <cstdint>"]
    lines += ["constexpr uint64_t k%s = %dull;" % (k, v) for k, v in sorted(ids.items())]
    boss = {"counter": "DefeatedEnemyNum.Enemy_DungeonBoss_Zorb", "quest": "Step_Zorb_Quest", "end": "Leave",
            "proof": ("Zorb_Proof", "Zorb_Outro"), "members": ("Zorb_Member", "Zorb_Appear")}
    lines.append("// (the end set of the test's boss, as the hashes progress_boss_sets.h would hold)")
    lines.append("constexpr uint32_t kZorbCounter = 0x%08x, kZorbQuest = 0x%08x, kZorbEnd = 0x%08x;" % (
        murmur3(boss["counter"]), murmur3(boss["quest"]), murmur3(boss["end"])))
    lines.append("constexpr uint32_t kZorbProof[2] = {0x%08x, 0x%08x}, kZorbMembers[2] = {0x%08x, 0x%08x};" % (
        tuple(murmur3(n) for n in boss["proof"] + boss["members"])))
    lines.append("constexpr uint32_t kZorbSteps[6] = {%s};" % ", ".join("0x%08x" % murmur3(n) for n in (
        "NotReady", "Ready", "Fight", "Win", "Leave", "Complete")))
    lines.append("constexpr uint32_t kGaleCounter = 0x%08x, kGaleQuest = 0x%08x, kGaleProof = 0x%08x, kGaleMissing = 0x%08x;" % (
        murmur3("DefeatedEnemyNum.Enemy_DungeonBoss_Gale"), murmur3("Step_Zorb_Quest"), murmur3("Gale_Proof"), murmur3("Gale_Undeclared")))
    Path(path).write_text("\n".join(lines) + "\n")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--sanitize", action="store_true", help="build with the address and undefined behaviour sanitizers")
    p.add_argument("--tsan", action="store_true", help="build with the thread sanitizer (the worker that reads the files publishes the catalogue)")
    a = p.parse_args()
    # (the C compiler beside the C++ one: g++ -> gcc, clang++ -> clang, x86_64-...-g++ -> x86_64-...-gcc)
    cc = a.cxx[:-2] if a.cxx.endswith("++") else "cc"
    if Path(cc).name == "g" or cc.endswith("-g"):
        cc += "cc"
    flags = ["-O1", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I" + str(ZSTD)]
    with tempfile.TemporaryDirectory(prefix="progress-catalog-") as tmp:
        tmp = Path(tmp)
        objs = []
        for i, f in enumerate(SOURCES):
            o = tmp / ("z%d.o" % i)
            subprocess.run([cc, "-c", str(ZSTD / f), "-o", str(o), "-w"] + flags, check=True)
            objs.append(str(o))
        game = tmp / "game"
        romfs(game / "romfs")
        header(tmp / "world.h")
        exe = tmp / "progress-catalog"
        cmd = [a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-pthread",
               str(ROOT / "tests/test_progress_catalog.cpp"), "-o", str(exe), "-I" + str(tmp), "-I" + str(ROOT / "gpu/vk")]
        if a.sanitize:
            cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        if a.tsan:
            cmd += ["-fsanitize=thread", "-fno-omit-frame-pointer"]
        subprocess.run(cmd + flags + objs, check=True)
        subprocess.run([str(exe), str(game / "romfs"), str(tmp / "no-such-game")], check=True)


if __name__ == "__main__":
    main()
