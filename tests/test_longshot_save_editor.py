"""scripts/longshot_save_editor.py and scripts/game_savefile.py, game-free: the save file format (a file read and written
unchanged is byte-for-byte what it was; the key table of 64-bit flags stays sorted), the catalogue read from a made-up game
(its flag list, items, placed objects, dungeons, quests), the report, and every command on made-up saves: set and clear, give
and its caps, start, copy, the backup, the refusals (a running game, another game version, an unknown target, a failed
write) and --dry-run. Temp folders only: no game file and no real save is read.

python -I -B tests/test_longshot_save_editor.py
"""
import contextlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import unittest
from unittest import mock

RUN_ALL_MODULES = ["zstandard"]   # (the made-up game's files are zstd frames: scripts/game_savefile.py reads them with it, or Python 3.14's own)

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import game_savefile as osf                      # noqa: E402
import longshot_save_editor as editor           # noqa: E402

h = osf.murmur3


# ---------------------------------------------------------------------------------------------------- file writers
def byml_dumps(root):
    """A little-endian BYML document of dicts, lists, strings, numbers, bools and None (what the readers take)."""
    keys, strs = set(), set()

    def walk(v):
        if isinstance(v, dict):
            for k, x in v.items():
                keys.add(k)
                walk(x)
        elif isinstance(v, list):
            for x in v:
                walk(x)
        elif isinstance(v, str):
            strs.add(v)

    walk(root)
    key_list, str_list = sorted(keys), sorted(strs)
    out = bytearray(16)

    def pad():
        while len(out) % 4:
            out.append(0)

    def table(items):
        pad()
        at, n, body = len(out), len(items), bytearray()
        base, offs = 4 + 4 * (len(items) + 1), []
        for s in items:
            offs.append(base + len(body))
            body += s.encode() + b"\0"
        offs.append(base + len(body))
        out.extend(bytes([0xC2]) + n.to_bytes(3, "little") + struct.pack("<%dI" % (n + 1), *offs) + body)
        return at

    kt, st = table(key_list), table(str_list)

    def emit(v):
        if v is None:
            return 0xFF, 0
        if isinstance(v, bool):
            return 0xD0, int(v)
        if isinstance(v, float):
            return 0xD2, struct.unpack("<I", struct.pack("<f", v))[0]
        if isinstance(v, int):
            if -(1 << 31) <= v < 0:
                return 0xD1, v & 0xFFFFFFFF
            if 0 <= v < (1 << 31):
                return 0xD1, v
            if v < (1 << 32):
                return 0xD3, v
            pad()
            at = len(out)
            out.extend(struct.pack("<Q", v))
            return 0xD5, at
        if isinstance(v, str):
            return 0xA0, str_list.index(v)
        if isinstance(v, list):
            kids = [emit(x) for x in v]
            pad()
            at = len(out)
            out.extend(bytes([0xC0]) + len(kids).to_bytes(3, "little") + bytes(t for t, _ in kids))
            pad()
            out.extend(b"".join(struct.pack("<I", x) for _, x in kids))
            return 0xC0, at
        kids = [(key_list.index(k), emit(x)) for k, x in sorted(v.items())]
        pad()
        at = len(out)
        out.extend(bytes([0xC1]) + len(kids).to_bytes(3, "little"))
        for k, (t, x) in kids:
            out.extend(k.to_bytes(3, "little") + bytes([t]) + struct.pack("<I", x))
        return 0xC1, at

    pad()
    root_at = emit(root)[1]
    out[0:16] = struct.pack("<2sHIII", b"YB", 2, kt, st, root_at)
    return bytes(out)


def sarc_dumps(files):
    names = sorted(files)
    nodes, name_block, data, offs = b"", b"", b"", []
    for n in names:
        offs.append(len(name_block) // 4)
        name_block += n.encode() + b"\0"
        while len(name_block) % 4:
            name_block += b"\0"
    for i, n in enumerate(names):
        while len(data) % 4:
            data += b"\0"
        nodes += struct.pack("<4I", i, 0x01000000 | offs[i], len(data), len(data) + len(files[n]))
        data += files[n]
    sfat = b"SFAT" + struct.pack("<HHI", 12, len(names), 101) + nodes
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0) + name_block
    start = 0x14 + len(sfat) + len(sfnt)
    start += -start % 4
    head = b"SARC" + struct.pack("<HHIIHH", 0x14, 0xFEFF, start + len(data), start, 0x100, 0)
    return head + sfat + sfnt + b"\0" * (start - 0x14 - len(sfat) - len(sfnt)) + data


def msbt_dumps(strings):
    """An MSBT in UTF-8 of {label: bytes of the text}."""
    labels = sorted(strings)
    offs, blob = [], b""
    base = 4 + 4 * len(labels)
    for k in labels:
        offs.append(base + len(blob))
        blob += strings[k] + b"\0"
    txt = struct.pack("<I", len(labels)) + b"".join(struct.pack("<I", o) for o in offs) + blob
    lbl_body = b"".join(bytes([len(k)]) + k.encode() + struct.pack("<I", i) for i, k in enumerate(labels))
    lbl = struct.pack("<I", 1) + struct.pack("<II", len(labels), 12) + lbl_body

    def section(tag, body):
        out = tag + struct.pack("<I", len(body)) + b"\0" * 8 + body
        return out + b"\0" * (-len(out) % 16)

    body = section(b"LBL1", lbl) + section(b"TXT2", txt)
    return b"MsgStdBn" + b"\xff\xfe\0\0\0\x03" + struct.pack("<HH", 2, 0) + struct.pack("<I", 0x20 + len(body)) + b"\0" * 10 + body


# ------------------------------------------------------------------------------------------------ the made-up game
def flag(name, tn, default, reset=8, **more):
    index = 2 if name.startswith("CaptionData") else 0     # (progress.sav is file 0, caption.sav file 2)
    return {"Hash": h(name), "DefaultValue": default, "ResetTypeValue": reset, "SaveFileIndex": index, **more}, tn


ROWS = [  # the pouch table: name, fields
    ("Item_Hookshot", {"PouchTabCategory": "Item", "PouchCategory": "Material"}),
    ("Weapon_Sword_Master", {"PouchTabCategory": "Equipment", "PouchCategory": "Weapon"}),
    ("Item_BombBag_Small", {"AfterExpansionMaxNum": 20, "MaxNumGameData": "Bomb", "PouchTabCategory": "KeyItem"}),
    ("Item_BombBag_Medium", {"AfterExpansionMaxNum": 30, "MaxNumGameData": "Bomb", "PouchTabCategory": "KeyItem"}),
    ("Item_Bomb", {"MaxNumGameData": "Bomb", "PouchStockable": True, "PouchTabCategory": "Item", "PouchCategory": "Material"}),
    ("Item_Wallet_Small", {"AfterExpansionMaxNum": 200, "MaxNumGameData": "Rupee"}),
    ("Item_Wallet_Medium", {"AfterExpansionMaxNum": 500, "MaxNumGameData": "Rupee"}),
    ("Item_Melody_ZeldaLullaby", {"PouchTabCategory": "KeyItem"}),
    ("Armor_Child_Mask_Goron", {"PouchTabCategory": "Equipment", "PouchCategory": "HeadArmor"}),
    ("Armor_Child_Mask_Amiibo0", {"PouchTabCategory": "Equipment", "PouchCategory": "HeadArmor"}),
    ("Item_FairyBless_MP", {"MPMax": 48}),
    ("Item_Stone_Forest", {"PouchTabCategory": "KeyItem"}),
    ("Item_Bottle_Poe", {"PouchSpecialDeal": "Bottle", "BottleItem": "Poe"}),
    ("Item_BombBundle_Small", {}),
    ("Pouch_Range_BowAndArrow_Fire", {}),
    ("Obj_Heart_Piece", {"PouchSpecialDeal": "HeartPiece"}),
    ("Item_Dungeon_Map", {}),
]
STOCK = {"Item_Hookshot", "Weapon_Sword_Master", "Item_BombBag_Small", "Item_BombBag_Medium", "Item_Bomb", "Item_Wallet_Small",
         "Item_Wallet_Medium", "Armor_Child_Mask_Goron", "Item_FairyBless_MP", "Item_Stone_Forest", "Obj_Heart_Piece",
         "Armor_Child_Mask_Amiibo0"}
IS_GET = {r for r, _ in ROWS if r not in ("Obj_Heart_Piece", "Item_Dungeon_Map")}
# placed objects: the 64-bit key of each is the placement's Hash
SKULL = {"a1": 0x1111000000000001, "a2": 0x2222000000000002, "b1": 0x3333000000000003}
CONTAINER, PIECE, CHEST_PIECE, CHEST = 0x4444000000000004, 0x5555000000000005, 0x6666000000000006, 0x7777000000000007
CHEST_ITEM, BEAN = 0x78, 0x81
CHESTS = [CHEST_PIECE, CHEST, 0x71, 0x72, 0x73, 0x74, CHEST_ITEM]
POE = "OtherArea_Defeat_BigPoe_01"
GOSSIP = ["BlewOcarinaByGossipStone.GOSSIP_OTHER_AREA_01", "BlewOcarinaByGossipStone.GOSSIP_LAKE_HYLIA_02"]
TOKENS = "PouchData.Item_Token_Gold.StockNum"
REVISION = 4242
CLOCK = 0xEF10B80F


def actor(gyaml, hash_, pos=(0.0, 0.0, 0.0), **dyn):
    out = {"Gyaml": gyaml, "Hash": hash_, "Translate": list(pos)}
    if dyn:
        out["Dynamic"] = dyn
    return out


def flag_list():
    flags = []
    add = lambda *a, **k: flags.append(flag(*a, **k))
    for r in IS_GET:
        add("IsGet." + r, "Bool", False)
    for r in STOCK:
        add("PouchData.%s.StockNum" % r, "Int", 0)
    for n in ("IsGameClear", "HeartPiece_Fishing", "HeartPiece_Dive", "Sequence_IsChildhood", "DungeonInfo.TestTemple.IsGetMap",
              "DungeonInfo.TestTemple.IsGetCompass", "DungeonInfo.TestTemple.IsGetBossKey", "IsGet.Item_Token_Gold",
              "IsPlantedMagicBean_SmallFarm.%d" % BEAN, POE, *GOSSIP):
        add(n, "Bool", n == "Sequence_IsChildhood")
    add(TOKENS, "Int", 0)      # (the tokens: no row of the made-up pouch, so no item entry of their own)
    for n, d in (("PlayerStatus.MaxLife", 12), ("PlayerStatus.Life", 12), ("PlayerStatus.CurrentRupee", 0),
                 ("PlayerStatus.MPMax", 0), ("System_CurrentBancIndex", 0), ("DungeonInfo.TestTemple.SmallKeyNum", 0),
                 ("DungeonInfo.TestTemple.SmallKeyTotalNum", 0), ("DefeatedEnemyNum.Enemy_DungeonBoss_Testa", 0),
                 ("DefeatedEnemyNum.Enemy_Test", 0), ("CaptionData.Life", 0), ("CaptionData.MaxLife", 0),
                 ("CaptionData.CurrentRupee", 0)):
        add(n, "Int", d)
    for k in ("Year", "Month", "Day", "Hour", "Minute", "Second"):
        add("CaptionData.Date." + k, "Int", 0)
    add("Step_QuestA", "Enum", h("NotReady"), RawValues=["NotReady", "Ready", "Step01", "Complete"])
    add("Step_QuestB", "Enum", h("Ready"), RawValues=["Ready", "Step01"])
    add("Step_Mini", "Enum", h("Ready"), RawValues=["Ready", "Playing", "Complete"])
    add("CaptionData.Item.Item_Melody_ZeldaLullaby", "Bool", False)
    add("Sequence_CurrentBanc", "String64", "")
    add("CaptionData.LocationName", "String64", "")
    for n in ("PlayerStatus.SavePos", "Player_Pos_For_Map", "CaptionData.Pos"):
        add(n, "Vector3", {"x": 0.0, "y": 0.0, "z": 0.0})
    for n in ("PlayerStatus.SavePosRadY", "Player_Rot_For_Map"):
        add(n, "Float", 0.0)
    add("Test_Array", "IntArray", [3, 1, 2])
    flags.append(({"Hash": CLOCK, "DefaultValue": 0, "ResetTypeValue": 0, "SaveFileIndex": 0}, "UInt64"))
    flags.append(({"Hash": 0x0CCCC6CD, "DefaultValue": "", "ResetTypeValue": 0, "SaveFileIndex": 2}, "String64"))
    for key in list(SKULL.values()) + [CONTAINER, PIECE]:
        flags.append(({"Hash": key, "ResetTypeValue": 24, "SaveFileIndex": 0}, "Bool64bitKey"))
    for chest_hash in CHESTS:      # (a chest is a Bool flag named by its placement's hash)
        add("IsTreasureBoxOpen.%d" % chest_hash, "Bool", False)
    members = ("IsGetMap", "IsGetCompass", "IsGetBossKey", "SmallKeyNum", "SmallKeyTotalNum")
    flags.append(({"Hash": h("DungeonInfo.TestTemple"), "ResetTypeValue": 0, "SaveFileIndex": -1,
                   "DefaultValue": [{"Hash": h(m), "Value": h("DungeonInfo.TestTemple." + m)} for m in members]}, "Struct"))
    return flags


def make_game(root):
    """A game folder with a romfs of made-up tables: the flag list, the pouch rows, the quests, three maps and a text archive."""
    rom = Path(root) / "romfs"

    def put(rel, data, zs=True):
        p = rom / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(osf.zs_compress(data) if zs else data)

    by_type = {}
    for ent, tn in flag_list():
        by_type.setdefault(tn, []).append(ent)
    put("GameData/GameDataList.Product.110.byml.zs", byml_dumps({"Data": by_type}))
    put("GameData/GameDataList.Product.110.revision.txt", b"%d\n" % REVISION, zs=False)
    put("RSDB/PouchActorInfo.Product.111.rstbl.byml.zs", byml_dumps([dict(r, __RowId=n) for n, r in ROWS]))
    put("RSDB/Challenge.Product.111.rstbl.byml.zs", byml_dumps([
        {"__RowId": "Work/Challenge/QuestA.game__challenge__Challenge.gyml", "Category": h("Main"),
         "Steps": [{"Name": "Ready"}, {"Name": "Step01"}]},
        {"__RowId": "Work/Challenge/QuestB.game__challenge__Challenge.gyml", "Category": h("Sub"),
         "Steps": [{"Name": "Ready"}, {"Name": "Step01"}]},
        {"__RowId": "Work/Challenge/Mini.game__challenge__Challenge.gyml", "Steps": [{"Name": "Ready"}, {"Name": "Playing"}]}]))
    chest = lambda hash_, drop, **k: actor("Obj_TBox_A_01", hash_, (1.0, 2.0, 3.0), Drop__DropActor=drop, **k)
    link = lambda src, dst: [{"Src": src, "Dst": dst, "Gyaml": "Reference", "Name": "Reference"}]
    anchors = [dict(actor("HeartPieceAnchor", 0xA1), Dynamic={"HeartPieceAnchor_GameDataPath": "HeartPiece_Fishing"}),
               dict(actor("HeartPieceAnchor", 0xA2), Dynamic={"HeartPieceAnchor_GameDataPath": "HeartPiece_Dive"}),
               dict(actor("HeartPieceAnchor", 0xA3), Links=link(0xA3, PIECE)),
               dict(actor("HeartPieceAnchor", 0xA4), Links=link(0xA4, CHEST_PIECE))]
    area = [actor("Enemy_Skulltula_Gold", SKULL["a1"], (10.0, 0.0, 5.0)), actor("Enemy_Skulltula_Gold", SKULL["a2"], (20.0, 0.0, 5.0)),
            actor("Obj_Heart_Piece", PIECE, (1.0, 2.0, 3.0)), chest(CHEST_PIECE, "Obj_Heart_Piece"), *anchors]
    for name in ("TestArea_Child", "TestArea_Adult"):
        put("Banc/TestArea/%s_Static.bcett.byml.zs" % name, byml_dumps({"Actors": area}))
        put("Banc/TestArea/%s_Dynamic.bcett.byml.zs" % name, byml_dumps({"Actors": []}))
    put("Banc/OtherArea/OtherArea_Static.bcett.byml.zs", byml_dumps({"Actors": [
        actor("Enemy_Skulltula_Gold", SKULL["b1"], (7.0, 0.0, 7.0)), chest(CHEST_ITEM, "Item_Hookshot"),
        actor("Obj_SmallFarm_A_01", BEAN), actor("Obj_SmallFarm_A_03", 0x82),      # (a soil the game keeps no flag for: no entry)
        actor("Enemy_Poe_Big", 0x83, PoeBig_IsCleared=POE)]}))
    put("Banc/TestTemple/TestTemple_Static.bcett.byml.zs", byml_dumps({"Actors": [
        chest(CHEST, "Item_Dungeon_Map"), chest(0x71, "Item_Dungeon_Compass"), chest(0x72, "Item_Dungeon_BossKey"),
        chest(0x73, "Item_Dungeon_SmallKey"), chest(0x74, "Item_Dungeon_SmallKey"), actor("Obj_Dungeon_SmallKey", 0x75),
        actor("Enemy_DungeonBoss_Testa", 0x76), actor("Obj_Heart_Container", CONTAINER)]}))
    put("Banc/TestTemple/TestTemple_Dynamic.bcett.byml.zs", byml_dumps({"Actors": []}))
    put("Banc/DreamWorld/EnemyMuseum_Static.bcett.byml.zs", byml_dumps({"Actors": [
        actor("Enemy_Test_Dictionary", 0xB1), actor("Enemy_DungeonBoss_Testa_Dictionary", 0xB2), actor("Enemy_NoCounter_Dictionary", 0xB3)]}))
    place = lambda x, z: {"Trans": [x, 5.0, z], "Rot": [0.0, 1.0, 0.0]}
    put("Banc/BancBasedResource/StartPos.byml.zs", byml_dumps({
        "TestArea_Child": {"": place(1.0, 1.0), "Gate": place(40.0, 40.0)}, "TestArea_Adult": {"": place(2.0, 2.0)},
        "TestTemple": {"EntrancePos": place(3.0, 3.0)}, "NoFiles": {"": place(0.0, 0.0)}}))
    box = lambda lo, hi: {"WorldAabbMin": {"X": lo, "Y": lo, "Z": lo}, "WorldAabbMax": {"X": hi, "Y": hi, "Z": hi}}
    for name, index, extra in (("TestArea_Child", 3, {}), ("TestArea_Adult", 3, {}), ("TestTemple", 8, {"IsChildWhenChangeBanc": True})):
        put("Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % name, byml_dumps(
            dict(AreaIndex=index, BaseLocation="Work/Location/%s.game__location__Location.gyml" % name.split("_")[0], **box(-100, 100),
                 **extra)), zs=False)
    names = {"Item_Hookshot_Name": b"Hookshot", "Weapon_Sword_Master_Name": b"Master \x0e\xc9\x00\r\x00\x00\x00Sword",
             "Enemy_DungeonBoss_Testa_Name": b"Testa", "Enemy_Test_Name": b"Tester"}
    put("Mals/USen.Product.110.sarc.zs", sarc_dumps({"ActorMsg/PouchContent.msbt": msbt_dumps(
        {k: v for k, v in names.items() if not k.startswith("Enemy")}),
        "ActorMsg/Enemy.msbt": msbt_dumps({k: v for k, v in names.items() if k.startswith("Enemy")})}))
    return str(root)


# -------------------------------------------------------------------------------------------------- the save files
TYPE_ORDER = ["Bool", "Int", "Enum", "Float", "String64", "Vector3", "UInt64", "IntArray"]


def make_sav(game, values=None, keys=(), revision=REVISION, caption=False):
    """A save file made from the made-up flag list: every flag of the file (progress: index 0; caption: 2) at its default,
    the ones in values (name or hash -> value) set."""
    values = {(k if isinstance(k, int) else h(k)): v for k, v in (values or {}).items()}
    want = 2 if caption else 0
    by_type = {}
    for ent, tn in flag_list():
        if tn in TYPE_ORDER and ent["SaveFileIndex"] == want:
            by_type.setdefault(tn, []).append(ent)
    table, entries = [], []
    for k, tn in enumerate(TYPE_ORDER, 1):
        for ent in by_type.get(tn, ()):
            entries.append((ent, tn))
        entries.append(({"Hash": 0, "_marker": k}, None))
    start = osf.TABLE + 8 * (len(entries) + 1)
    blob = bytearray()
    for ent, tn in entries:
        if tn is None:
            table.append(struct.pack("<II", 0, ent["_marker"]))
            continue
        v = values.get(ent["Hash"], ent["DefaultValue"])
        if tn == "Bool":
            word = int(bool(v))
        elif tn == "Int":
            word = v & 0xFFFFFFFF
        elif tn == "Enum":
            word = v if isinstance(v, int) else h(v)
        elif tn == "Float":
            word = struct.unpack("<I", struct.pack("<f", v))[0]
        else:
            word = start + len(blob)
            if tn == "String64":
                blob += str(v).encode().ljust(64, b"\0")
            elif tn == "Vector3":
                blob += struct.pack("<3f", *(v.values() if isinstance(v, dict) else v))
            elif tn == "UInt64":
                blob += struct.pack("<Q", v)
            elif tn == "IntArray":
                blob += struct.pack("<I%di" % len(v), len(v), *v)
        table.append(struct.pack("<II", ent["Hash"], word))
    keys_at = start + len(blob)
    table.append(struct.pack("<II", osf.TAIL_HASH, keys_at))
    body = struct.pack("<III", osf.MAGIC, revision, start).ljust(osf.TABLE, b"\0") + b"".join(table)
    assert len(body) == start
    return body + bytes(blob) + struct.pack("<%dQ" % (len(keys) + 1), *sorted(keys), 0)


def make_save_folder(folder, game=None, slots=(0,), **kw):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "account.sav").write_bytes(b"account")
    (folder / "option.sav").write_bytes(b"option")
    for n in slots:
        d = folder / ("slot_%02d" % n)
        d.mkdir(exist_ok=True)
        (d / "progress.sav").write_bytes(make_sav(game, **kw))
        (d / "caption.sav").write_bytes(make_sav(game, caption=True, values={"CaptionData.Date.Year": 2026, "CaptionData.Date.Month": 11,
                                                                            "CaptionData.Date.Day": 9, "CaptionData.Date.Hour": 20,
                                                                            "CaptionData.Date.Minute": 8}))
    return folder


# ------------------------------------------------------------------------------------------------------------ cases
class Case(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory()
        cls.game_dir = make_game(Path(cls._tmp.name) / "game")
        cls.game = editor.Game(cls.game_dir)

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.addCleanup(self._t.cleanup)
        self.tmp = Path(self._t.name)
        self.save = self.tmp / "save" / "5a3c9e1f0b7d24680000000000000001"
        self.backups = self.tmp / "backups"
        idle = mock.patch.object(editor.saves, "running_games", return_value=[])
        self.running = idle.start()
        self.addCleanup(idle.stop)

    def sav(self, **kw):
        return osf.SaveFile(make_sav(self.game, **kw), self.game.data, "made-up")

    def run_main(self, *args, game=True):
        out, err = io.StringIO(), io.StringIO()
        argv = (["--game", self.game_dir] if game else []) + ["--save", str(self.save), "--backup-dir", str(self.backups)] + list(args)
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = editor.main(argv)
        return code, out.getvalue(), err.getvalue()

    def run_refused(self, *args):
        """run_main, but an exception that escapes main (a traceback for the person) fails the test."""
        try:
            return self.run_main(*args)
        except Exception as e:
            self.fail("%s: %s escaped the command: %s" % (" ".join(args), type(e).__name__, e))

    def slot(self, n=0):
        return osf.SaveFile.read(str(self.save / ("slot_%02d" % n) / "progress.sav"), self.game.data)

    def caption(self, n=0):
        return osf.SaveFile.read(str(self.save / ("slot_%02d" % n) / "caption.sav"), self.game.data)

    def report(self, n=0):
        code, out, err = self.run_main("report", str(n), "--json")
        self.assertEqual(code, 0, err)
        return json.loads(out)["slots"][0]

    def category(self, report, ident):
        return next(c for c in report["categories"] if c["id"] == ident)


class Format(Case):
    def test_a_file_read_and_written_unchanged_is_what_it_was(self):
        for kw in ({}, {"keys": [SKULL["a1"], PIECE], "values": {"PlayerStatus.MaxLife": 40, "Sequence_CurrentBanc": "TestTemple"}},
                   {"caption": True}):
            data = make_sav(self.game, **kw)
            self.assertEqual(osf.SaveFile(data, self.game.data).to_bytes(), data)

    def test_values_read_back_as_they_were_made(self):
        s = self.sav(values={"PlayerStatus.MaxLife": 40, "Sequence_CurrentBanc": "TestTemple", "IsGameClear": True,
                             "PlayerStatus.SavePos": (1.0, 2.0, 3.0), "Step_QuestA": "Step01", CLOCK: 3 * (1 << 32) + 3600})
        self.assertEqual(s.get(h("PlayerStatus.MaxLife")), 40)
        self.assertEqual(s.get(h("Sequence_CurrentBanc")), "TestTemple")
        self.assertIs(s.get(h("IsGameClear")), True)
        self.assertEqual(s.get(h("PlayerStatus.SavePos")), (1.0, 2.0, 3.0))
        self.assertEqual(self.game.data.enum_name(h("Step_QuestA"), s.get(h("Step_QuestA"))), "Step01")
        self.assertEqual(s.get(CLOCK), 3 * (1 << 32) + 3600)

    def test_setting_a_value_changes_only_that_value(self):
        data = make_sav(self.game)
        s = osf.SaveFile(data, self.game.data)
        s.set(h("PlayerStatus.CurrentRupee"), 123)
        s.set(h("Sequence_CurrentBanc"), "TestArea_Child")
        changed = [i for i, (a, b) in enumerate(zip(data, s.to_bytes())) if a != b]
        self.assertTrue(changed and len(s.to_bytes()) == len(data))
        self.assertEqual(osf.SaveFile(s.to_bytes(), self.game.data).get(h("PlayerStatus.CurrentRupee")), 123)
        with self.assertRaises(osf.Fail):
            s.set(h("Sequence_CurrentBanc"), "x" * 64)     # (longer than the string holds)

    def test_the_key_table_stays_sorted_and_ends_in_zero(self):
        s = self.sav(keys=[SKULL["b1"], SKULL["a1"]])
        self.assertTrue(s.add_key(SKULL["a2"]) and not s.add_key(SKULL["a2"]))
        self.assertTrue(s.remove_key(SKULL["a1"]) and not s.remove_key(SKULL["a1"]))
        out = s.to_bytes()
        n = (len(out) - s.keys_at) // 8
        table = struct.unpack_from("<%dQ" % n, out, s.keys_at)
        self.assertEqual(table, (SKULL["a2"], SKULL["b1"], 0))
        self.assertEqual(osf.SaveFile(out, self.game.data).keys, [SKULL["a2"], SKULL["b1"]])

    def test_a_file_that_is_not_a_save_is_refused(self):
        data = make_sav(self.game, keys=[SKULL["a1"], SKULL["a2"]])
        o = osf.SaveFile(data, self.game.data).keys_at
        swapped = bytearray(data)
        swapped[o:o + 16] = data[o + 8:o + 16] + data[o:o + 8]          # (the key table out of order)
        for bad in (b"", b"x" * 100, bytes(4) + data[4:], data[:o], bytes(swapped), data[:-8] + b"\1" * 8):
            with self.assertRaises(osf.Fail, msg=bad[:8]):
                osf.SaveFile(bad, self.game.data)

    def test_the_hash_is_murmur3(self):
        self.assertEqual(h(""), 0)
        self.assertEqual(h("a"), 0x3C2569B2)
        self.assertEqual(h("abcd"), 0x43ED676A)
        self.assertEqual(h("hello"), 0x248BFA47)

    def test_the_game_files_are_found_from_the_game_folder_or_the_romfs(self):
        self.assertEqual(osf.GameFiles(self.game_dir).root, osf.GameFiles(os.path.join(self.game_dir, "romfs")).root)
        with self.assertRaises(osf.Fail):
            osf.GameFiles(self.tmp)

    def test_the_text_archive_gives_names_and_drops_control_tags(self):
        names = editor.Names(self.game.files)
        self.assertEqual(names.of("Weapon_Sword_Master"), "Master Sword")
        self.assertEqual(names.of("Item_Hookshot"), "Hookshot")
        self.assertEqual(names.of("Item_Bottle_Poe"), "Item Bottle Poe")    # (no text: the identifier, cut into words)
        with self.assertRaises(osf.Fail):
            editor.Names(self.game.files, "XXxx")


class Storage(Case):
    """A string, a vector, a 64-bit number or an array is kept outside its table entry, at an offset into the data section. A
    file whose offset points anywhere else (the header, the table, the keys, past the end of the file) is damaged and is refused
    when it is opened: an edit that followed the offset would write into the table or the keys, or past the end."""

    FLAGS = {"String64": h("Sequence_CurrentBanc"), "Vector3": h("PlayerStatus.SavePos"), "UInt64": CLOCK, "IntArray": h("Test_Array")}
    SET = {"String64": "flag:Sequence_CurrentBanc=Hello", "Vector3": "flag:PlayerStatus.SavePos=1,2,3",
           "UInt64": "flag:0xEF10B80F=5", "IntArray": "flag:Test_Array=1:7"}

    def places(self, good):
        return {"the header": 4, "the table": osf.TABLE, "the end of the table": good.start - 8, "the key table": good.keys_at,
                "across the end of the data": good.keys_at - 4, "past the end of the file": len(good.b) + 100, "far away": 0xFFFFFFF0}

    def padded(self, data):
        """The save with four spare bytes at the end of the data section: a value can then lie across its end without lying over another."""
        data, good = bytearray(data), osf.SaveFile(data, self.game.data)
        struct.pack_into("<I", data, good.start - 4, good.keys_at + 4)     # (the table's last entry: where the key table is now)
        return bytes(data[:good.keys_at]) + bytes(4) + bytes(data[good.keys_at:])

    def points(self, kind, place, data=None):
        """The made-up save (padded) with the table entry of `kind` pointing at `place` (a name of places(), or an offset)."""
        data = bytearray(self.padded(data or make_sav(self.game)))
        good = osf.SaveFile(bytes(data), self.game.data)
        struct.pack_into("<I", data, good.at[self.FLAGS[kind]] + 4, self.places(good).get(place, place))
        return bytes(data)

    def damaged_slot(self, bad, number=0):
        make_save_folder(self.save, self.game, slots=(0, 1))
        (self.save / ("slot_%02d" % number) / "progress.sav").write_bytes(bad)

    def test_a_value_that_lies_outside_the_data_section_is_refused_when_the_file_is_opened(self):
        for kind in self.FLAGS:
            for place in self.places(osf.SaveFile(make_sav(self.game), self.game.data)):
                if kind == "IntArray" and place == "across the end of the data":
                    continue        # (four bytes of zero are an empty array and do lie inside: its count past the end is the next check)
                with self.subTest(kind=kind, place=place):
                    with self.assertRaises(osf.Fail) as caught:
                        osf.SaveFile(self.points(kind, place), self.game.data, "made-up")
                    self.assertEqual(caught.exception.code, "damaged")

    def test_an_array_whose_count_runs_past_the_data_section_is_refused(self):
        data = bytearray(make_sav(self.game))
        good = osf.SaveFile(bytes(data), self.game.data)
        for count in (0x1000000, 0xFFFFFFFF):
            struct.pack_into("<I", data, good._word(self.FLAGS["IntArray"]), count)
            with self.subTest(count=count):
                with self.assertRaises(osf.Fail) as caught:
                    osf.SaveFile(bytes(data), self.game.data)
                self.assertEqual(caught.exception.code, "damaged")

    def test_two_values_that_share_bytes_are_refused(self):
        data = bytearray(make_sav(self.game))
        good = osf.SaveFile(bytes(data), self.game.data)
        other = good.at[h("Player_Pos_For_Map")]
        for shift in (0, 4, 8):         # (the same place, partly the same, the last bytes)
            struct.pack_into("<I", data, other + 4, good._word(h("PlayerStatus.SavePos")) + shift)
            with self.subTest(shift=shift):
                with self.assertRaises(osf.Fail) as caught:
                    osf.SaveFile(bytes(data), self.game.data)
                self.assertEqual(caught.exception.code, "damaged")
        struct.pack_into("<I", data, other + 4, good._word(h("PlayerStatus.SavePos")) + 12)     # (the next bytes: fine)
        osf.SaveFile(bytes(data), self.game.data)

    def test_no_command_writes_through_a_damaged_offset(self):
        for kind in self.FLAGS:
            for place in ("the header", "the table", "the key table", "past the end of the file"):
                self.damaged_slot(self.points(kind, place))
                before = {p: p.read_bytes() for p in sorted(self.save.rglob("*")) if p.is_file()}
                for args in (("set", "0", self.SET[kind]), ("give", "0", "hearts=4"), ("start", "0", "TestTemple/EntrancePos"),
                             ("clear", "0", "skulltulas"), ("copy", "0", "3")):
                    with self.subTest(kind=kind, place=place, args=args):
                        code, out, err = self.run_main(*args, "--json")
                        self.assertEqual((code, json.loads(out).get("error", {}).get("code")), (1, "damaged"))
                        self.assertEqual({p: p.read_bytes() for p in sorted(self.save.rglob("*")) if p.is_file()}, before)
                        self.assertFalse(self.backups.exists())

    def test_the_refusal_is_said_in_text_and_names_the_slot(self):
        self.damaged_slot(self.points("String64", "the table"))
        code, out, err = self.run_main("set", "0", self.SET["String64"])
        self.assertEqual(code, 1)
        self.assertIn("slot_00/progress.sav", err)
        self.assertIn("outside the data section", err)

    def test_a_report_says_which_slot_is_damaged_and_still_reads_the_others(self):
        self.damaged_slot(self.points("String64", "the table"))
        code, out, err = self.run_main("report", "--json")
        self.assertEqual((code, err), (0, ""))
        slots = json.loads(out)["slots"]
        self.assertIn("outside the data section", slots[0]["unreadable"])
        self.assertEqual(slots[0]["slot"], "slot_00")
        self.assertNotIn("unreadable", slots[1])
        self.assertTrue(slots[1]["categories"])
        code, out, err = self.run_main("report", "0", "--json")
        self.assertEqual((code, json.loads(out)["error"]["code"]), (1, "damaged"))

    def test_only_the_flags_the_game_lists_are_judged(self):
        data = bytearray(make_sav(self.game))
        entry = osf.SaveFile(bytes(data), self.game.data).at[h("PlayerStatus.SavePos")]
        struct.pack_into("<II", data, entry, 0x12345678, 0xFFFFFFF0)       # (a flag this game does not list, its word nonsense)
        osf.SaveFile(bytes(data), self.game.data)

    def test_a_save_of_another_version_that_does_not_fit_the_flag_list_is_said_to_be_that(self):
        data = make_sav(self.game, revision=REVISION + 1)
        with self.assertRaises(osf.Fail) as caught:
            osf.SaveFile(self.points("Vector3", "the table", data), self.game.data)
        self.assertEqual(caught.exception.code, "other_version")
        self.assertIn("another game version", str(caught.exception))


class CatalogueTest(Case):
    def cat(self):
        return self.game.catalogue

    def ids(self, category):
        return [e.ident for e in self.cat().cats[category].entries]

    def test_the_pouch_is_cut_into_the_categories(self):
        self.assertEqual(self.ids("equipment"), ["Weapon_Sword_Master"])
        self.assertEqual(self.ids("masks"), ["Armor_Child_Mask_Goron"])       # (nothing gives the amiibo mask)
        self.assertEqual(self.ids("songs"), ["Item_Melody_ZeldaLullaby"])
        self.assertEqual(self.ids("quest"), ["Item_Stone_Forest"])
        self.assertEqual(sorted(self.ids("upgrades")), ["Item_BombBag_Medium", "Item_BombBag_Small", "Item_FairyBless_MP",
                                                        "Item_Wallet_Medium", "Item_Wallet_Small"])
        self.assertEqual(sorted(self.ids("items")), ["Item_Bomb", "Item_Bottle_Poe", "Item_Hookshot"])
        for left_out in ("Item_BombBundle_Small", "Pouch_Range_BowAndArrow_Fire", "Obj_Heart_Piece", "Item_Dungeon_Map"):
            self.assertNotIn(left_out, [e.ident for c in self.cat().cats.values() for e in c.entries])

    def test_each_game_object_is_one_entry_even_when_two_maps_place_it(self):
        areas = {e.area: sum(1 for x in self.cat().cats["skulltulas"].entries if x.area == e.area) for e in self.cat().cats["skulltulas"].entries}
        self.assertEqual(areas, {"OtherArea": 1, "TestArea": 2})
        self.assertEqual(len(self.cat().cats["heart-containers"].entries), 1)

    def test_heart_pieces_come_from_the_games_markers(self):
        kinds = sorted(type(e).__name__ for e in self.cat().cats["heart-pieces"].entries)
        self.assertEqual(kinds, ["FlagEntry", "FlagEntry", "FlagEntry", "KeyEntry"])     # (two named flags, a chest, a placed piece)
        self.assertEqual(self.cat().hearts["max"], 3 + 1 + 1)      # (3 to start, a container, 4 pieces make a heart)

    def test_the_dungeon_is_read_from_its_struct_and_its_placements(self):
        self.assertEqual(sorted(e.ident for e in self.cat().cats["dungeons"].entries), ["bosskey", "compass", "map"])
        keys = self.cat().cats["small-keys"].entries
        self.assertEqual([(e.area, e.of) for e in keys], [("TestTemple", 3)])    # (two chests and one that lies about)

    def test_bosses_enemies_and_quests(self):
        self.assertEqual([(e.area, e.ident) for e in self.cat().cats["bosses"].entries], [("TestTemple", "Testa")])
        self.assertEqual([e.ident for e in self.cat().cats["enemies"].entries], ["Enemy_Test"])    # (a statue with no counter is no entry)
        self.assertEqual([e.ident for e in self.cat().cats["story"].entries], ["QuestA"])
        self.assertEqual([e.ident for e in self.cat().cats["side-quests"].entries], ["QuestB"])
        self.assertEqual([e.ident for e in self.cat().cats["mini-games"].entries], ["Mini"])       # (the quest with no kind)
        self.assertFalse(self.cat().cats["mini-games"].counted)
        self.assertTrue(all(c.counted for k, c in self.cat().cats.items() if k != "mini-games"))

    def test_names_come_from_the_games_text(self):
        self.assertEqual(self.cat().by_id["equipment/weapon_sword_master"].label, "Master Sword")
        self.assertEqual(self.cat().by_id["bosses/testtemple/testa"].label, "Testa")

    def test_find_takes_an_id_a_name_a_plural_or_a_part(self):
        for text in ("Item_Bomb", "bomb", "Bombs", "item bomb"):
            self.assertEqual(self.cat().find(text).ident, "Item_Bomb", text)
        self.assertEqual(self.cat().find("master sword").ident, "Weapon_Sword_Master")
        with self.assertRaises(osf.Fail):
            self.cat().find("wallet")        # (two of them)
        with self.assertRaises(osf.Fail):
            self.cat().find("nothing like it")

    def test_select_takes_all_a_category_an_area_and_an_entry(self):
        c = self.cat()
        self.assertEqual(len(c.select("all")), sum(len(x.entries) for x in c.cats.values() if x.counted))      # (not the mini-games)
        self.assertEqual(len(c.select("skulltulas")), 3)
        self.assertEqual(len(c.select("skulltulas/TestArea")), 2)
        self.assertEqual([e.ident for e in c.select("skulltulas/testarea/1")], ["1"])
        self.assertEqual(c.select("Weapon_Sword_Master")[0].cat, "equipment")
        with self.assertRaises(osf.Fail):
            c.select("skulltulas/Nowhere")


class Collections(Case):
    def test_bean_soils_big_poes_and_gossip_stones_are_read_from_the_game(self):
        cat = self.game.catalogue
        self.assertEqual([(e.area, e.flag) for e in cat.cats["beans"].entries], [("OtherArea", h("IsPlantedMagicBean_SmallFarm.%d" % BEAN))])
        self.assertEqual([(e.area, e.flag) for e in cat.cats["big-poes"].entries], [("OtherArea", h(POE))])
        # (a stone's zone is its map's name in capitals, or the lake's, which stands in another map)
        self.assertEqual(sorted((e.area, e.ident, e.flag) for e in cat.cats["gossip-stones"].entries),
                         [("LakeHylia", "2", h(GOSSIP[1])), ("OtherArea", "1", h(GOSSIP[0]))])
        make_save_folder(self.save, self.game, values={POE: True})
        r = self.report()
        self.assertEqual([(c["have"], c["of"]) for c in r["categories"] if c["id"] in ("beans", "big-poes", "gossip-stones")],
                         [(0, 1), (1, 1), (0, 2)])


class Follows(Case):
    """What the game writes with a Gold Skulltula, a heart piece or a chest is written with it."""

    def setUp(self):
        super().setUp()
        make_save_folder(self.save, self.game, values={"PlayerStatus.Life": 8})

    def test_the_tokens_follow_the_gold_skulltulas(self):
        code, out, err = self.run_main("set", "0", "skulltulas/TestArea", "--dry-run", "--json")
        self.assertEqual(code, 0, err)
        self.assertIn("  and Gold Skulltula tokens: 0 -> 2", json.loads(out)["said"])
        self.assertEqual(self.slot().get(h(TOKENS)), 0)                       # (a dry run writes nothing)
        self.run_main("set", "0", "skulltulas/TestArea")
        self.assertEqual((self.slot().get(h(TOKENS)), self.slot().get(h("IsGet.Item_Token_Gold"))), (2, True))
        self.run_main("clear", "0", "skulltulas/TestArea/1")
        self.assertEqual(self.slot().get(h(TOKENS)), 1)
        self.run_main("clear", "0", "skulltulas")
        self.assertEqual((self.slot().get(h(TOKENS)), self.slot().get(h("IsGet.Item_Token_Gold"))), (0, False))

    def test_four_heart_pieces_make_a_heart_and_a_container_is_one(self):
        life = lambda: (self.slot().get(h("PlayerStatus.MaxLife")), self.slot().get(h("PlayerStatus.Life")),
                        self.slot().get(h("PouchData.Obj_Heart_Piece.StockNum")))
        self.run_main("set", "0", "heart-pieces/TestArea/1", "heart-pieces/TestArea/2", "heart-pieces/TestArea/3")
        self.assertEqual(life(), (12, 8, 3))
        self.run_main("set", "0", "heart-pieces/TestArea/4")
        self.assertEqual(life(), (16, 16, 0))                 # (a heart won fills the hearts)
        self.run_main("set", "0", "heart-containers")
        self.assertEqual(life(), (20, 20, 0))
        self.run_main("clear", "0", "heart-pieces/TestArea/2")
        self.assertEqual(life(), (16, 16, 3))
        self.assertEqual(self.caption().get(h("CaptionData.MaxLife")), 16)    # (the slot card follows)

    def test_a_chest_opened_gives_what_it_holds_and_one_closed_takes_nothing_away(self):
        self.run_main("set", "0", "chests/OtherArea/1")
        self.assertTrue(self.slot().get(h("IsGet.Item_Hookshot")))
        self.run_main("clear", "0", "chests/OtherArea/1")
        self.assertTrue(self.slot().get(h("IsGet.Item_Hookshot")))      # (Link may have it from elsewhere)

    def test_a_count_made_by_hand_stays_when_nothing_it_follows_changed(self):
        self.run_main("set", "0", "flag:%s=5" % TOKENS, "flag:PlayerStatus.MaxLife=40")
        self.run_main("set", "0", "beans", "big-poes", "gossip-stones")
        self.assertEqual((self.slot().get(h(TOKENS)), self.slot().get(h("PlayerStatus.MaxLife"))), (5, 40))


class ReportTest(Case):
    def test_a_new_save_has_nothing_and_says_what_is_missing(self):
        make_save_folder(self.save, self.game)
        r = self.report()
        self.assertFalse(r["complete"])
        self.assertEqual(r["slot"], "slot_00")
        self.assertEqual(r["saved"], "2026-11-09 20:08")
        self.assertEqual(r["hearts"], 3.0)
        sk = self.category(r, "skulltulas")
        self.assertEqual((sk["have"], sk["of"]), (0, 3))
        self.assertEqual(sorted(a["area"] for a in sk["areas"]), ["OtherArea", "TestArea"])
        self.assertEqual(len(sk["missing"]), 3)
        self.assertEqual(self.category(r, "hearts")["of"], 5)
        self.assertEqual(self.category(r, "rupees")["of"], 0)         # (no wallet: nothing to hold)

    def test_what_the_save_has_is_counted(self):
        make_save_folder(self.save, self.game, keys=[SKULL["a1"], SKULL["b1"], PIECE, CONTAINER],
                         values={"IsGet.Item_Hookshot": True, "PlayerStatus.MaxLife": 20, "IsGet.Item_Wallet_Small": True,
                                 "PlayerStatus.CurrentRupee": 150, "Step_QuestA": "Complete", "Step_QuestB": "Step01",
                                 "DungeonInfo.TestTemple.SmallKeyTotalNum": 2, "DungeonInfo.TestTemple.IsGetMap": True,
                                 "DefeatedEnemyNum.Enemy_DungeonBoss_Testa": 1, "HeartPiece_Dive": True,
                                 "Sequence_CurrentBanc": "TestArea_Adult", "Sequence_IsChildhood": False,
                                 CLOCK: 2 * (1 << 32) + 3600 * 13 + 60 * 5})
        r = self.report()
        have = {c["id"]: (c["have"], c["of"]) for c in r["categories"]}
        self.assertEqual(have["skulltulas"], (2, 3))
        self.assertEqual(have["items"], (1, 3))
        self.assertEqual(have["upgrades"], (1, 5))
        self.assertEqual(have["hearts"], (5, 5))
        self.assertEqual(have["heart-containers"], (1, 1))
        self.assertEqual(have["rupees"], (150, 200))
        self.assertEqual(have["story"], (1, 1))
        self.assertEqual(have["side-quests"], (1, 1))             # (QuestB ends at Step01: that is done)
        self.assertEqual(have["small-keys"], (2, 3))
        self.assertEqual(have["dungeons"], (1, 3))
        self.assertEqual(have["bosses"], (1, 1))
        self.assertEqual((r["age"], r["place"]["name"], r["clock"]), ("adult", "Test Area", "day 2 13:05"))
        self.assertEqual(r["rupees"], 150)

    def test_heart_pieces_and_chests_are_read_from_their_flags(self):
        make_save_folder(self.save, self.game, keys=[PIECE], values={
            "HeartPiece_Fishing": True, "IsTreasureBoxOpen.%d" % CHEST_PIECE: True, "IsTreasureBoxOpen.%d" % 0x72: True})
        r = self.report()
        pieces, chests = self.category(r, "heart-pieces"), self.category(r, "chests")
        self.assertEqual((pieces["have"], pieces["of"]), (3, 4))
        self.assertEqual(len(pieces["missing"]), 1)
        self.assertIn("Heart Piece Dive", pieces["missing"][0]["label"])      # (the one marker whose own flag is not set)
        self.assertEqual((chests["have"], chests["of"]), (2, 7))
        self.assertEqual(sorted((a["area"], a["have"], a["of"]) for a in chests["areas"]),
                         [("OtherArea", 0, 1), ("TestArea", 1, 1), ("TestTemple", 1, 5)])
        self.assertIn("Dungeon Map", " ".join(m["label"] for m in chests["missing"]))      # (what the chest holds, from its placement)
        self.assertIn("room", chests["missing"][0]["note"])

    def test_a_complete_save_says_so(self):
        make_save_folder(self.save, self.game)
        code, out, err = self.run_main("set", "0", "all")
        self.assertEqual(code, 0, err)
        r = self.report()
        self.assertTrue(r["complete"], [(c["id"], c["have"], c["of"]) for c in r["categories"] if c["have"] < c["of"]])
        code, out, _ = self.run_main("report", "0")
        self.assertIn("100%", out)

    def test_text_report_names_the_missing_with_their_ids_and_json_has_the_same_numbers(self):
        make_save_folder(self.save, self.game, slots=(0, 3))
        code, out, _ = self.run_main("report", "--missing")
        self.assertEqual(code, 0)
        self.assertIn("slot_00", out)
        self.assertIn("slot_03", out)
        self.assertIn("[skulltulas/TestArea/1]", out)
        self.assertIn("Master Sword  [equipment/Weapon_Sword_Master]", out)
        code, js, _ = self.run_main("report", "--json")
        self.assertEqual([s["slot"] for s in json.loads(js)["slots"]], ["slot_00", "slot_03"])

    def test_a_damaged_slot_is_said_and_does_not_hide_the_others(self):
        make_save_folder(self.save, self.game, slots=(0, 1))
        (self.save / "slot_01" / "progress.sav").write_bytes(b"not a save " * 20)
        code, out, _ = self.run_main("report")
        self.assertEqual(code, 0)
        self.assertIn("slot_00: ", out)
        self.assertIn("slot_01: cannot be read", out)
        code, js, _ = self.run_main("report", "--json")
        self.assertEqual([("unreadable" in s) for s in json.loads(js)["slots"]], [False, True])
        code, _, err = self.run_main("report", "1")       # (asked for by number: the reason is the error)
        self.assertEqual(code, 1)
        self.assertIn("no save header", err)

    def test_report_changes_nothing(self):
        make_save_folder(self.save, self.game)
        before = {p: p.read_bytes() for p in self.save.rglob("*.sav")}
        self.run_main("report")
        self.assertEqual({p: p.read_bytes() for p in self.save.rglob("*.sav")}, before)
        self.assertFalse(self.backups.exists())


class Commands(Case):
    def setUp(self):
        super().setUp()
        make_save_folder(self.save, self.game, slots=(0, 1), keys=[SKULL["a1"]],
                         values={"IsGet.Item_BombBag_Small": True, "PouchData.Item_BombBag_Small.StockNum": 1,
                                 "IsGet.Item_Wallet_Small": True, "Sequence_CurrentBanc": "TestArea_Child"})

    def test_set_and_clear_a_category_an_area_an_entry(self):
        self.assertEqual(self.run_main("set", "0", "skulltulas/TestArea")[0], 0)
        self.assertEqual(self.slot().keys, sorted([SKULL["a1"], SKULL["a2"]]))
        self.assertEqual(self.run_main("set", "0", "skulltulas/OtherArea/1")[0], 0)
        self.assertEqual(len(self.slot().keys), 3)
        self.assertEqual(self.run_main("clear", "0", "skulltulas")[0], 0)
        self.assertEqual(self.slot().keys, [])
        self.assertEqual(self.run_main("set", "0", "Item_Hookshot", "bosses", "story", "dungeons")[0], 0)
        s = self.slot()
        self.assertTrue(s.get(h("IsGet.Item_Hookshot")) and s.get(h("PouchData.Item_Hookshot.StockNum")) == 1)
        self.assertEqual(s.get(h("DefeatedEnemyNum.Enemy_DungeonBoss_Testa")), 1)
        self.assertEqual(self.game.data.enum_name(h("Step_QuestA"), s.get(h("Step_QuestA"))), "Complete")
        self.assertTrue(s.get(h("DungeonInfo.TestTemple.IsGetBossKey")))
        self.run_main("clear", "0", "Item_Hookshot", "story")
        s = self.slot()
        self.assertFalse(s.get(h("IsGet.Item_Hookshot")))
        self.assertEqual(s.get(h("PouchData.Item_Hookshot.StockNum")), 0)
        self.assertEqual(self.game.data.enum_name(h("Step_QuestA"), s.get(h("Step_QuestA"))), "NotReady")

    def test_mini_games_are_listed_but_never_count_for_100_percent_or_for_all(self):
        self.run_main("set", "0", "all")
        r = self.report()
        mini = self.category(r, "mini-games")
        self.assertEqual((mini["have"], mini["of"], mini["counted"]), (0, 1, False))     # (`all` leaves them alone)
        self.assertTrue(r["complete"])
        self.assertEqual(self.run_main("set", "0", "mini-games")[0], 0)                  # (by name they are set like any category)
        self.assertEqual(self.category(self.report(), "mini-games")["have"], 1)
        code, out, _ = self.run_main("report", "0", "--missing")
        self.assertNotIn("Mini-games", out)

    def cat_ids(self):
        return list(self.game.catalogue.cats)

    def test_set_all_then_clear_all_leaves_a_save_with_nothing_but_the_start(self):
        self.assertEqual(self.run_main("set", "0", "all")[0], 0)
        self.assertEqual(self.run_main("clear", "0", "all")[0], 0)
        r = self.report()
        self.assertTrue(all(c["have"] == 0 or c["id"] == "hearts" for c in r["categories"]),
                        [(c["id"], c["have"]) for c in r["categories"]])
        self.assertEqual(r["hearts"], 3.0)

    def test_a_quest_that_ends_at_its_last_listed_step_is_set_to_it(self):
        self.run_main("set", "0", "side-quests")
        self.assertEqual(self.game.data.enum_name(h("Step_QuestB"), self.slot().get(h("Step_QuestB"))), "Step01")

    def test_a_flag_by_name_or_hash_with_its_value(self):
        self.assertEqual(self.run_main("set", "0", "flag:IsGameClear")[0], 0)
        self.assertTrue(self.slot().get(h("IsGameClear")))
        self.assertEqual(self.run_main("clear", "0", "flag:0x%08x" % h("IsGameClear"))[0], 0)
        self.assertFalse(self.slot().get(h("IsGameClear")))
        self.assertEqual(self.run_main("set", "0", "flag:PlayerStatus.CurrentRupee=77", "flag:Step_QuestA=Step01")[0], 0)
        s = self.slot()
        self.assertEqual(s.get(h("PlayerStatus.CurrentRupee")), 77)
        self.assertEqual(self.game.data.enum_name(h("Step_QuestA"), s.get(h("Step_QuestA"))), "Step01")
        code, _, err = self.run_main("set", "0", "flag:PlayerStatus.CurrentRupee")
        self.assertEqual(code, 1)
        self.assertIn("give its value", err)
        code, _, err = self.run_main("set", "0", "flag:No_Such_Flag")
        self.assertEqual(code, 1)
        self.assertIn("no such flag", err)

    def test_the_slot_card_follows_hearts_and_rupees(self):
        self.assertEqual(self.run_main("give", "0", "hearts=4", "rupees=120")[0], 0)
        cap = self.caption()
        self.assertEqual((cap.get(h("CaptionData.MaxLife")), cap.get(h("CaptionData.Life")), cap.get(h("CaptionData.CurrentRupee"))),
                         (16, 16, 120))
        self.assertEqual(cap.get(h("CaptionData.Date.Year")), 2026)      # (the date stays: an edit is not a save)

    def test_give_hearts_rupees_and_their_limits(self):
        self.assertEqual(self.run_main("give", "0", "hearts=5")[0], 0)
        self.assertEqual(self.slot().get(h("PlayerStatus.MaxLife")), 20)
        for bad in ("hearts=6", "hearts=0", "rupees=201", "rupees=-1", "hearts"):
            code, _, err = self.run_main("give", "0", bad)
            self.assertEqual(code, 1, bad)
        self.assertEqual(self.slot().get(h("PlayerStatus.CurrentRupee")), 0)
        self.assertEqual(self.run_main("give", "0", "rupees")[0], 0)           # (no number: the wallet's full)
        self.assertEqual(self.slot().get(h("PlayerStatus.CurrentRupee")), 200)
        self.assertEqual(self.run_main("give", "0", "Item_Wallet_Medium", "rupees=500")[0], 0)
        self.assertEqual(self.slot().get(h("PlayerStatus.CurrentRupee")), 500)

    def test_give_an_item_and_counted_items_within_the_cap_the_bag_sets(self):
        self.assertEqual(self.run_main("give", "0", "bombs=20")[0], 0)
        s = self.slot()
        self.assertEqual((s.get(h("PouchData.Item_Bomb.StockNum")), s.get(h("IsGet.Item_Bomb"))), (20, True))
        code, _, err = self.run_main("give", "0", "bombs=21")
        self.assertEqual(code, 1)
        self.assertIn("0 to 20", err)
        self.run_main("give", "0", "Item_BombBag_Medium", "bombs=30")
        self.assertEqual(self.slot().get(h("PouchData.Item_Bomb.StockNum")), 30)
        make_save_folder(self.save, self.game, slots=(2,))          # (no bag at all)
        code, _, err = self.run_main("give", "2", "bombs=1")
        self.assertEqual(code, 1)
        self.assertIn("give Item_BombBag_Small first", err)

    def test_give_without_a_number_fills_a_counted_item_and_gives_a_plain_one(self):
        self.run_main("give", "0", "bomb", "hookshot", "master sword")
        s = self.slot()
        self.assertEqual(s.get(h("PouchData.Item_Bomb.StockNum")), 20)
        self.assertTrue(s.get(h("IsGet.Item_Hookshot")) and s.get(h("IsGet.Weapon_Sword_Master")))

    def test_the_magic_meter_follows_the_magic_item(self):
        self.run_main("give", "0", "Item_FairyBless_MP")
        self.assertEqual(self.slot().get(h("PlayerStatus.MPMax")), 48)
        self.run_main("clear", "0", "Item_FairyBless_MP")
        self.assertEqual(self.slot().get(h("PlayerStatus.MPMax")), 0)

    def test_a_boss_takes_its_heart_container_and_boss_key_with_it(self):
        self.run_main("set", "0", "bosses")
        s = self.slot()
        self.assertEqual(s.get(h("DefeatedEnemyNum.Enemy_DungeonBoss_Testa")), 1)
        self.assertTrue(s.has_key(CONTAINER) and s.get(h("DungeonInfo.TestTemple.IsGetBossKey")))
        self.run_main("clear", "0", "bosses")
        s = self.slot()
        self.assertFalse(s.has_key(CONTAINER) or s.get(h("DungeonInfo.TestTemple.IsGetBossKey")))

    def test_a_higher_tier_keeps_the_lower_ones(self):
        make_save_folder(self.save, self.game, slots=(2,))
        self.assertEqual(self.run_main("give", "2", "Item_BombBag_Medium")[0], 0)
        s = self.slot(2)
        for tier in ("Small", "Medium"):
            self.assertTrue(s.get(h("IsGet.Item_BombBag_%s" % tier)) and s.get(h("PouchData.Item_BombBag_%s.StockNum" % tier)) == 1)
        self.run_main("clear", "2", "Item_BombBag_Small")      # (taking the small one takes the bigger ones with it)
        s = self.slot(2)
        self.assertFalse(s.get(h("IsGet.Item_BombBag_Small")) or s.get(h("IsGet.Item_BombBag_Medium")))

    def test_the_slot_card_mirrors_the_items_it_draws(self):
        self.run_main("set", "0", "songs")
        self.assertTrue(self.caption().get(h("CaptionData.Item.Item_Melody_ZeldaLullaby")))
        self.run_main("clear", "0", "songs")
        self.assertFalse(self.caption().get(h("CaptionData.Item.Item_Melody_ZeldaLullaby")))

    def test_give_small_keys(self):
        self.assertEqual(self.run_main("give", "0", "TestTemple-keys=2")[0], 0)
        s = self.slot()
        self.assertEqual((s.get(h("DungeonInfo.TestTemple.SmallKeyNum")), s.get(h("DungeonInfo.TestTemple.SmallKeyTotalNum"))), (2, 2))
        self.assertEqual(self.run_main("give", "0", "TestTemple-keys=4")[0], 1)
        self.assertEqual(self.run_main("give", "0", "Nowhere-keys=1")[0], 1)

    def test_an_unknown_target_or_item_changes_nothing_at_all(self):
        before = {p: p.read_bytes() for p in self.save.rglob("*.sav")}
        for args in (("set", "0", "skulltulas", "no-such-thing"), ("give", "0", "hearts=5", "no-such-item"), ("set", "9", "all")):
            code, _, err = self.run_main(*args)
            self.assertEqual(code, 1, args)
        self.assertEqual({p: p.read_bytes() for p in self.save.rglob("*.sav")}, before)
        self.assertFalse(self.backups.exists())

    def test_start_puts_link_in_a_named_place(self):
        self.assertEqual(self.run_main("start", "0", "TestArea/Gate", "--age", "child")[0], 0)
        s = self.slot()
        self.assertEqual(s.get(h("Sequence_CurrentBanc")), "TestArea_Child")
        self.assertEqual(s.get(h("System_CurrentBancIndex")), 3)
        self.assertEqual([round(v, 1) for v in s.get(h("PlayerStatus.SavePos"))], [40.0, 5.0, 40.0])
        self.assertEqual([round(v, 1) for v in s.get(h("Player_Pos_For_Map"))], [40.0, 5.0, 40.0])
        self.assertTrue(s.get(h("Sequence_IsChildhood")))
        cap = self.caption()
        self.assertEqual(cap.get(h("CaptionData.LocationName")), "TestArea")
        self.assertEqual(cap.get(0x0CCCC6CD), "TestArea/TestArea_Child")
        self.assertEqual(self.run_main("start", "0", "TestArea/", "--age", "adult")[0], 0)
        s = self.slot()
        self.assertEqual((s.get(h("Sequence_CurrentBanc")), s.get(h("Sequence_IsChildhood"))), ("TestArea_Adult", False))
        self.assertEqual(self.run_main("start", "0", "EntrancePos")[0], 0)        # (a name only one area has)
        self.assertEqual(self.slot().get(h("Sequence_CurrentBanc")), "TestTemple")

    def test_start_refuses_what_the_game_could_not_load(self):
        before = (self.save / "slot_00" / "progress.sav").read_bytes()
        for args in (("TestArea/Gate",), ("TestArea/Nowhere", "--age", "child"), ("Nowhere/",), ("NoFiles/",),
                     ("TestArea_Adult/", "--age", "child")):
            code, _, err = self.run_main("start", "0", *args)
            self.assertEqual(code, 1, (args, err))
        self.assertEqual((self.save / "slot_00" / "progress.sav").read_bytes(), before)

    def test_start_says_when_the_game_will_make_link_another_age(self):
        code, out, _ = self.run_main("start", "0", "TestTemple/EntrancePos", "--age", "adult")
        self.assertEqual(code, 0)
        self.assertIn("the game makes Link child when he enters TestTemple", out)
        self.assertFalse(self.slot().get(h("Sequence_IsChildhood")))

    def test_copy_a_slot_to_another(self):
        self.assertEqual(self.run_main("set", "0", "skulltulas")[0], 0)
        self.assertEqual(self.run_main("copy", "0", "4")[0], 0)
        for name in ("progress.sav", "caption.sav"):
            self.assertEqual((self.save / "slot_04" / name).read_bytes(), (self.save / "slot_00" / name).read_bytes())
        self.assertEqual(self.report(4)["slot"], "slot_04")
        code, _, err = self.run_main("copy", "0", "1")
        self.assertEqual(code, 1)
        self.assertIn("--overwrite", err)
        self.assertEqual(self.run_main("copy", "0", "1", "--overwrite")[0], 0)
        self.assertEqual((self.save / "slot_01" / "progress.sav").read_bytes(), (self.save / "slot_00" / "progress.sav").read_bytes())
        self.assertEqual(self.run_main("copy", "0", "0")[0], 1)

    def test_a_slot_that_is_already_that_way_is_not_written(self):
        self.run_main("set", "0", "skulltulas")
        n = len(list(self.backups.iterdir()))
        code, out, _ = self.run_main("set", "0", "skulltulas")
        self.assertEqual(code, 0)
        self.assertIn("Nothing to change", out)
        self.assertEqual(len(list(self.backups.iterdir())), n)


class Safety(Case):
    def setUp(self):
        super().setUp()
        make_save_folder(self.save, self.game, slots=(0, 1))

    def tree(self):
        return {str(p.relative_to(self.save)): p.read_bytes() for p in sorted(self.save.rglob("*")) if p.is_file()}

    def test_every_write_makes_a_backup_of_the_whole_save_first(self):
        before = self.tree()
        self.assertEqual(self.run_main("set", "0", "skulltulas")[0], 0)
        (backup,) = self.backups.iterdir()
        self.assertRegex(backup.name, r"^edit-.+-\d{8}-\d{6}$")
        self.assertEqual({str(p.relative_to(backup)): p.read_bytes() for p in sorted(backup.rglob("*")) if p.is_file()}, before)
        self.assertNotEqual(self.tree(), before)
        self.run_main("clear", "0", "skulltulas")
        self.assertEqual(len(list(self.backups.iterdir())), 2)     # (a second write, a second backup)

    def test_a_running_game_stops_every_write_and_not_the_report(self):
        self.running.return_value = ["Longshot"]
        before = self.tree()
        for args in (("set", "0", "all"), ("give", "0", "hearts=4"), ("start", "0", "TestTemple/EntrancePos"), ("copy", "0", "3")):
            code, _, err = self.run_main(*args)
            self.assertEqual(code, 1, args)
            self.assertIn("close Longshot first", err)
        self.assertEqual(self.tree(), before)
        self.assertFalse(self.backups.exists())
        self.assertEqual(self.run_main("report")[0], 0)
        self.assertEqual(self.run_main("set", "0", "skulltulas", "--force")[0], 0)     # (the person says the check is wrong)

    def test_dry_run_says_what_would_change_and_writes_nothing(self):
        before = self.tree()
        code, out, _ = self.run_main("set", "0", "skulltulas", "--dry-run")
        self.assertEqual(code, 0)
        self.assertIn("set skulltulas: 3 of 3 changed", out)
        self.assertIn("Dry run", out)
        self.assertEqual(self.tree(), before)
        self.assertFalse(self.backups.exists())
        self.assertEqual(self.run_main("copy", "0", "4", "--dry-run")[0], 0)
        self.assertEqual(self.tree(), before)
        self.running.assert_not_called()

    def test_a_save_of_another_game_version_is_not_edited(self):
        (self.save / "slot_01" / "progress.sav").write_bytes(make_sav(self.game, revision=REVISION + 1))
        before = self.tree()
        code, _, err = self.run_main("set", "1", "all")
        self.assertEqual(code, 1)
        self.assertIn("another game version", err)
        self.assertEqual(self.tree(), before)
        code, out, _ = self.run_main("report", "1")        # (it can still be looked at)
        self.assertEqual(code, 0)
        self.assertIn("another game version", out)

    def test_a_failed_write_puts_the_files_back(self):
        before = self.tree()
        real = osf.write_atomic
        calls = []

        def second_one_fails(path, data):
            calls.append(path)
            if len(calls) == 2:
                raise OSError("disk full")
            real(path, data)

        with mock.patch.object(osf, "write_atomic", second_one_fails), self.assertRaises(OSError):
            self.run_main("give", "0", "hearts=4")                  # (progress.sav, then caption.sav)
        self.assertEqual(self.tree(), before)

    def test_a_write_that_reads_back_wrong_puts_the_files_back(self):
        before = self.tree()
        real = osf.write_atomic

        def lies(path, data):     # (once: the first write is wrong, the ones that put the files back are right)
            real(path, data[:-1] + bytes([data[-1] ^ 1]) if not calls else data)
            calls.append(path)

        calls = []

        with mock.patch.object(osf, "write_atomic", lies):
            code, _, err = self.run_main("set", "0", "skulltulas")
        self.assertEqual(code, 1)
        self.assertIn("reads back different", err)
        self.assertEqual(self.tree(), before)

    # -- a write that fails, and the files put back: when that fails too, say so
    def writes(self, plan, then="ok"):
        """write_atomic with a plan: the n-th call (1, 2, ...) does what plan[n] says, and a call the plan does not name does `then`:
        'ok', 'fail' (raises OSError, writes nothing) or 'wrong' (writes the data with its last byte changed)."""
        real, calls = osf.write_atomic, []

        def write(path, data):
            calls.append(os.path.basename(path))
            what = plan.get(len(calls), then)
            if what == "fail":
                raise OSError("disk full")
            real(path, data if what == "ok" else data[:-1] + bytes([data[-1] ^ 1]))

        return mock.patch.object(osf, "write_atomic", write)

    def test_a_restore_that_fails_too_is_reported_and_the_files_are_not_said_to_be_put_back(self):
        before = self.tree()
        with self.writes({1: "ok"}, then="fail"):         # (progress.sav is written, caption.sav fails, and so does putting progress.sav back)
            code, out, err = self.run_refused("give", "0", "hearts=4")
        self.assertEqual(code, 1)
        (backup,) = self.backups.iterdir()
        self.assertIn("slot_00/progress.sav", err)
        self.assertIn(str(backup), err)
        self.assertNotIn("the files were put back", err)
        self.assertNotIn("caption.sav", err)           # (its write never started: it holds what it did, and that is checked)
        self.assertEqual(self.slot().get(h("PlayerStatus.MaxLife")), 16)      # (the live slot does hold the edit)
        self.assertEqual((backup / "slot_00" / "progress.sav").read_bytes(), before["slot_00/progress.sav"])

    def test_a_restore_that_fails_too_is_a_json_error_that_names_the_files_and_the_backup(self):
        with self.writes({1: "ok"}, then="fail"):
            code, out, err = self.run_refused("give", "0", "hearts=4", "--json")
        error = json.loads(out)["error"]
        (backup,) = self.backups.iterdir()
        self.assertEqual((code, err, error["code"]), (1, "", "restore_failed"))
        self.assertEqual(error["not_restored"], ["slot_00/progress.sav"])
        self.assertEqual(error["backup"], str(backup))
        self.assertIn("NOT", error["message"])

    def test_a_restore_that_writes_the_wrong_bytes_is_not_a_restore(self):
        with self.writes({1: "ok", 2: "fail", 3: "wrong"}):        # (putting progress.sav back "works" and the file is not what it was)
            code, out, err = self.run_refused("give", "0", "hearts=4", "--json")
        error = json.loads(out)["error"]
        self.assertEqual((code, error["code"], error.get("not_restored")), (1, "restore_failed", ["slot_00/progress.sav"]))

    def test_a_new_slot_that_cannot_be_removed_again_is_reported_too(self):
        real_unlink = os.unlink

        def unlink(path, *args, **kw):
            if str(path).endswith("caption.sav"):
                raise PermissionError("denied")
            return real_unlink(path, *args, **kw)

        with self.writes({1: "ok"}, then="fail"), mock.patch.object(os, "unlink", unlink):     # (copy writes caption.sav, then progress.sav)
            code, out, err = self.run_refused("copy", "0", "3", "--json")
        error = json.loads(out)["error"]
        self.assertEqual((code, error["code"], error.get("not_restored")), (1, "restore_failed", ["slot_03/caption.sav"]))
        self.assertTrue((self.save / "slot_03" / "caption.sav").exists())

    def test_files_that_are_put_back_are_still_said_to_be(self):
        before = self.tree()
        with self.writes({1: "ok", 2: "fail"}):
            code, out, err = self.run_refused("give", "0", "hearts=4", "--json")
        error = json.loads(out)["error"]
        (backup,) = self.backups.iterdir()
        self.assertEqual((code, error["code"], error["backup"]), (1, "io_error", str(backup)))
        self.assertNotIn("not_restored", error)
        self.assertEqual(self.tree(), before)

    def test_a_new_slot_is_removed_again_when_its_write_fails(self):
        before = self.tree()
        with self.writes({1: "ok", 2: "fail"}):         # (copy writes caption.sav, then progress.sav fails)
            code, out, err = self.run_refused("copy", "0", "3", "--json")
        error = json.loads(out)["error"]
        self.assertEqual((code, error["code"], error.get("not_restored")), (1, "io_error", None))
        self.assertEqual(self.tree(), before)
        self.assertFalse((self.save / "slot_03").exists())

    def test_the_backup_cannot_be_inside_the_save(self):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = editor.main(["--game", self.game_dir, "--save", str(self.save), "--backup-dir", str(self.save / "slot_00"), "set", "0", "all"])
        self.assertEqual(code, 1)
        self.assertIn("outside the save folder", err.getvalue())

    def test_no_slot_and_no_game_say_so(self):
        code, _, err = self.run_main("report", "5")
        self.assertEqual(code, 1)
        self.assertIn("no slot_05", err)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, {"LONGSHOT_GAME": ""}), contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = editor.main(["--save", str(self.save), "report"])
        self.assertEqual(code, 1)
        self.assertIn("--game is needed", err.getvalue())

    def test_files_are_written_whole_beside_their_place(self):
        seen = []
        real = osf.write_atomic
        with mock.patch.object(osf, "write_atomic", lambda p, d: (seen.append(os.path.basename(p)), real(p, d))):
            self.run_main("give", "0", "hearts=4")
        self.assertEqual(seen, ["progress.sav", "caption.sav"])
        self.assertEqual(sorted(p.name for p in (self.save / "slot_00").iterdir()), ["caption.sav", "progress.sav"])

    # -- a save that moves on while a command works (a game saves and quits, another editor writes)
    def disk_moves_on(self, relative, data):
        """The file is replaced after the command has read its slot and prepared the edit, just before it commits."""
        real = editor.commit

        def commit(*args, **kw):
            (self.save / relative).parent.mkdir(exist_ok=True)
            (self.save / relative).write_bytes(data)
            return real(*args, **kw)

        return mock.patch.object(editor, "commit", commit)

    def test_a_file_that_changed_since_it_was_read_is_never_written_over(self):
        newer = make_sav(self.game, values={"PlayerStatus.CurrentRupee": 55})
        newer_card = make_sav(self.game, caption=True, values={"CaptionData.Date.Year": 2027})
        cases = [(("set", "0", "skulltulas"), "slot_00/progress.sav", newer),
                 (("set", "0", "skulltulas"), "slot_00/caption.sav", newer_card),    # (the card moved on, not the progress)
                 (("give", "0", "hearts=4"), "slot_00/progress.sav", newer),
                 (("start", "0", "TestTemple/EntrancePos"), "slot_00/progress.sav", newer),
                 (("copy", "0", "3"), "slot_03/progress.sav", newer),                # (the destination appeared)
                 (("copy", "0", "1", "--overwrite"), "slot_01/progress.sav", newer), # (the destination moved on)
                 (("copy", "0", "3"), "slot_00/progress.sav", newer),                # (the source moved on)
                 (("set", "0", "skulltulas", "--force"), "slot_00/progress.sav", newer)]    # (--force is for the process check only)
        for args, relative, data in cases:
            with self.subTest(args=args, changed=relative):
                shutil.rmtree(self.save, ignore_errors=True)
                shutil.rmtree(self.backups, ignore_errors=True)
                make_save_folder(self.save, self.game, slots=(0, 1))
                expected = self.tree()
                expected[str(Path(relative))] = data
                with self.disk_moves_on(relative, data):
                    code, out, err = self.run_main(*args, "--json")
                doc = json.loads(out)
                self.assertEqual((code, doc["ok"], doc.get("error", {}).get("code")), (1, False, "changed_meanwhile"), doc)
                self.assertEqual(self.tree(), expected)         # (the newer file is still there, nothing else was touched)
                self.assertFalse(self.backups.exists())

    def test_the_refusal_to_write_over_a_newer_save_is_said_in_text_too(self):
        newer = make_sav(self.game, values={"PlayerStatus.CurrentRupee": 55})
        with self.disk_moves_on("slot_00/progress.sav", newer):
            code, out, err = self.run_main("give", "0", "hearts=4")
        self.assertEqual(code, 1)
        self.assertIn("slot_00/progress.sav changed since this command read it", err)
        self.assertEqual((self.save / "slot_00" / "progress.sav").read_bytes(), newer)

    def test_a_game_that_starts_while_the_command_works_is_seen_before_anything_is_written(self):
        before = self.tree()
        for args in (("set", "0", "all"), ("give", "0", "hearts=4"), ("start", "0", "TestTemple/EntrancePos"), ("copy", "0", "3")):
            with self.subTest(args=args):
                self.running.side_effect = [[], ["Longshot"]]    # (no game when the slot is read, one by the time it is written)
                code, out, err = self.run_main(*args, "--json")
                self.assertEqual((code, json.loads(out).get("error", {}).get("code")), (1, "running"), args)
                self.assertEqual(self.tree(), before)
                self.assertFalse(self.backups.exists())

    def test_the_running_game_check_comes_before_the_slot_is_read(self):
        for args in (("set", "0", "skulltulas"), ("give", "0", "hearts=4"), ("start", "0", "TestTemple/EntrancePos"), ("copy", "0", "3")):
            with self.subTest(args=args):
                order, real = [], editor.SaveFileOrNone
                self.running.side_effect = lambda order=order: (order.append("running"), [])[1]
                with mock.patch.object(editor, "SaveFileOrNone", lambda path, game, order=order: (order.append("read"), real(path, game))[1]):
                    self.assertEqual(self.run_main(*args)[0], 0, args)
                self.assertEqual(order[0], "running", (args, order))

    def test_a_file_that_changes_while_the_backup_is_made_is_not_written_over_either(self):
        newer = make_sav(self.game, values={"PlayerStatus.CurrentRupee": 55})
        real = editor.backup

        def backup_then_the_game_saves(*args, **kw):
            where = real(*args, **kw)
            (self.save / "slot_00" / "progress.sav").write_bytes(newer)
            return where

        with mock.patch.object(editor, "backup", backup_then_the_game_saves):
            code, out, err = self.run_main("give", "0", "hearts=4", "--json")
        self.assertEqual((code, json.loads(out).get("error", {}).get("code")), (1, "changed_meanwhile"))
        self.assertEqual((self.save / "slot_00" / "progress.sav").read_bytes(), newer)

    def test_a_card_that_is_gone_when_the_edit_is_finished_is_a_changed_file(self):
        real = editor.sync_caption

        def card_removed(cat, slot):
            os.unlink(self.save / "slot_00" / "caption.sav")
            real(cat, slot)

        expected = self.tree()
        del expected[str(Path("slot_00/caption.sav"))]
        with mock.patch.object(editor, "sync_caption", card_removed):
            code, out, err = self.run_main("give", "0", "hearts=4", "--json")
        self.assertEqual((code, json.loads(out).get("error", {}).get("code")), (1, "changed_meanwhile"))
        self.assertEqual(self.tree(), expected)


class BadValues(Case):
    """A value that is not a number, does not fit its flag or has the wrong shape is a refusal with a reason code (bad_value or
    out_of_range): one JSON object with --json, one line without it, the save and the backup folder untouched. Never a traceback."""

    CASES = [(("give", "0", "hearts=abc"), "bad_value"), (("give", "0", "hearts=1.5"), "bad_value"),
             (("give", "0", "rupees=abc"), "bad_value"), (("give", "0", "TestTemple-keys=abc"), "bad_value"),
             (("give", "0", "bombs=abc"), "bad_value"), (("give", "0", "Item_Hookshot=abc"), "bad_value"),
             (("give", "0", "bombs=99999999999999999999"), "out_of_range"),
             (("set", "0", "flag:PlayerStatus.CurrentRupee=abc"), "bad_value"),
             (("set", "0", "flag:PlayerStatus.CurrentRupee=99999999999"), "out_of_range"),
             (("set", "0", "flag:PlayerStatus.CurrentRupee=-99999999999"), "out_of_range"),
             (("set", "0", "flag:PlayerStatus.SavePosRadY=abc"), "bad_value"),
             (("set", "0", "flag:PlayerStatus.SavePosRadY=1e39"), "out_of_range"),
             (("set", "0", "flag:PlayerStatus.SavePos=1,2"), "bad_value"),
             (("set", "0", "flag:PlayerStatus.SavePos=1,2,3,4"), "bad_value"),
             (("set", "0", "flag:PlayerStatus.SavePos=1,x,3"), "bad_value"),
             (("set", "0", "flag:0xEF10B80F=-1"), "out_of_range"),
             (("set", "0", "flag:0xEF10B80F=0x1ffffffffffffffff"), "out_of_range"),
             (("set", "0", "flag:0xEF10B80F=abc"), "bad_value"),
             (("set", "0", "flag:Test_Array=abc"), "bad_value"), (("set", "0", "flag:Test_Array=1"), "bad_value"),
             (("set", "0", "flag:Test_Array=x:1"), "bad_value"), (("set", "0", "flag:Test_Array=1:abc"), "bad_value"),
             (("set", "0", "flag:Test_Array=1:99999999999"), "out_of_range"),
             (("set", "0", "flag:0xZZ=1"), "bad_value"),
             (("set", "0", "flag:Step_QuestA=Nope"), "bad_value"),
             (("set", "0", "flag:Sequence_CurrentBanc=\udc80"), "bad_value")]        # (text that cannot be written as UTF-8)

    def setUp(self):
        super().setUp()
        make_save_folder(self.save, self.game, slots=(0,), values={"IsGet.Item_BombBag_Small": True, "IsGet.Item_Wallet_Small": True,
                                                                  "PouchData.Item_BombBag_Small.StockNum": 1})
        self.before = {p: p.read_bytes() for p in sorted(self.save.rglob("*")) if p.is_file()}

    def untouched(self):
        self.assertEqual({p: p.read_bytes() for p in sorted(self.save.rglob("*")) if p.is_file()}, self.before)
        self.assertFalse(self.backups.exists())

    def test_every_bad_value_is_one_json_refusal_with_its_reason_code(self):
        for args, code in self.CASES:
            with self.subTest(args=args):
                rc, out, err = self.run_refused(*args, "--json")
                self.assertEqual((rc, err), (1, ""))
                error = json.loads(out)["error"]
                self.assertEqual(error["code"], code, error)
                self.assertTrue(error["message"])
                self.untouched()

    def test_every_bad_value_is_one_line_of_text_and_no_traceback(self):
        for args, code in self.CASES:
            with self.subTest(args=args):
                rc, out, err = self.run_refused(*args)
                self.assertEqual((rc, out), (1, ""))
                self.assertTrue(err.startswith("error: ") and err.count("\n") == 1, err)
                self.untouched()

    def test_set_refuses_a_value_that_does_not_fit_its_flag(self):
        s = self.sav()
        data = s.to_bytes()
        for flag, value, code in (("PlayerStatus.CurrentRupee", 2 ** 40, "out_of_range"), ("PlayerStatus.CurrentRupee", "abc", "bad_value"),
                                  ("PlayerStatus.SavePosRadY", 1e39, "out_of_range"), (CLOCK, -1, "out_of_range"),
                                  (CLOCK, 2 ** 64, "out_of_range"), ("PlayerStatus.SavePos", (1.0, 2.0), "bad_value"),
                                  ("PlayerStatus.SavePos", (1.0, 2.0, 3.0, 4.0), "bad_value"), ("PlayerStatus.SavePos", 5, "bad_value"),
                                  ("Test_Array", (0, 2 ** 40), "out_of_range")):
            with self.subTest(flag=flag, value=value):
                with self.assertRaises(osf.Fail) as caught:
                    s.set(flag if isinstance(flag, int) else h(flag), value)
                self.assertEqual(caught.exception.code, code)
                self.assertEqual(s.to_bytes(), data)

    def test_the_values_that_do_fit_are_still_written(self):
        code, out, err = self.run_main("set", "0", "flag:PlayerStatus.SavePos=1,2,3", "flag:Test_Array=1:-7", "flag:0xEF10B80F=0xffffffffffffffff",
                                       "flag:PlayerStatus.CurrentRupee=-5")
        self.assertEqual((code, err), (0, ""))
        s = self.slot()
        self.assertEqual((s.get(h("PlayerStatus.SavePos")), s.get(h("Test_Array")), s.get(CLOCK), s.get(h("PlayerStatus.CurrentRupee"))),
                         ((1.0, 2.0, 3.0), [3, -7, 2], 2 ** 64 - 1, -5))


class Listings(Case):
    def test_the_switch_the_tool_reads_is_in_the_save_editors_guide(self):
        source = (ROOT / "scripts" / "longshot_save_editor.py").read_text(encoding="utf-8")
        docs = (ROOT / "docs" / "user" / "save-editor.md").read_text(encoding="utf-8")
        for name in sorted(set(re.findall(r'environ\.get\("(LONGSHOT_[A-Z_]+)"', source))):
            self.assertIn("`%s`" % name, docs, "%s is not named in the save editor's guide" % name)

    def test_targets_items_and_places(self):
        make_save_folder(self.save, self.game)
        code, out, _ = self.run_main("targets")
        self.assertEqual(code, 0)
        self.assertIn("skulltulas/TestArea  (2)", out)
        code, out, _ = self.run_main("items")
        self.assertIn("Item_Bomb", out)
        self.assertIn("counted: give Item_Bomb=N", out)
        code, out, _ = self.run_main("places", "Temple")
        self.assertIn("TestTemple: EntrancePos", out)
        self.assertNotIn("TestArea", out)
        code, out, _ = self.run_main("places")
        self.assertIn("NoFiles: (default)   (cannot be loaded: no placement files)", out)


class JsonOutput(Case):
    """--json: one JSON object on stdout for every command, a schema version in each, a reason code for every refusal; the text
    output is the same as without it (the other checks)."""

    def setUp(self):
        super().setUp()
        make_save_folder(self.save, self.game, slots=(0, 1), keys=[SKULL["a1"]],
                         values={"IsGet.Item_BombBag_Small": True, "IsGet.Item_Wallet_Small": True,
                                 "Sequence_CurrentBanc": "TestArea_Child"})
        make_save_folder(self.save, self.game, slots=(2,))      # (no bomb bag, no wallet in this one)

    def run_json(self, *args, code=None):
        rc, out, err = self.run_main(*args, "--json")
        self.assertEqual(err, "", args)       # (nothing on stderr: the reason is in the object)
        doc = json.loads(out)
        self.assertEqual(doc["schema"], editor.SCHEMA, args)
        if code is not None:
            self.assertEqual(rc, code, args)
        return rc, doc

    def refused(self, code, *args):
        rc, doc = self.run_json(*args, code=1)
        self.assertFalse(doc["ok"], args)
        self.assertEqual(doc["error"]["code"], code, (args, doc["error"]))
        self.assertTrue(doc["error"]["message"], args)
        return doc

    def test_report_has_a_schema_version(self):
        rc, doc = self.run_json("report", code=0)
        self.assertEqual(doc["schema"], 1)
        self.assertEqual([s["slot"] for s in doc["slots"]], ["slot_00", "slot_01", "slot_02"])

    def test_set_says_what_changed_and_where_the_backup_is(self):
        rc, doc = self.run_json("set", "0", "skulltulas/TestArea", "flag:IsGameClear", code=0)
        self.assertTrue(doc["ok"] and doc["changed"] and not doc["dry_run"])
        self.assertEqual((doc["command"], doc["slot"]), ("set", "slot_00"))
        self.assertEqual(doc["changes"][0], {"target": "skulltulas/TestArea", "entries": 2, "changed": 1})
        self.assertEqual(doc["changes"][1], {"target": "flag:IsGameClear", "before": False, "after": True})
        self.assertEqual(doc["said"][0], "set skulltulas/TestArea: 1 of 2 changed")
        self.assertEqual(doc["files"][0], "slot_00/progress.sav")      # (the made-up caption is not in step with its slot: it is written too)
        self.assertTrue(os.path.isdir(doc["backup"]) and doc["backup"].startswith(str(self.backups)))
        self.assertEqual(doc["read_back"]["complete"], False)
        self.assertIsInstance(doc["read_back"]["missing_total"], int)
        self.assertTrue(self.slot().get(h("IsGameClear")))

    def test_nothing_to_change_and_dry_run(self):
        self.run_main("set", "0", "skulltulas")
        n = len(list(self.backups.iterdir()))
        rc, doc = self.run_json("set", "0", "skulltulas", code=0)
        self.assertTrue(doc["ok"] and not doc["changed"] and doc["backup"] is None and doc["files"] == [])
        self.assertEqual(len(list(self.backups.iterdir())), n)
        before = (self.save / "slot_01" / "progress.sav").read_bytes()
        rc, doc = self.run_json("clear", "1", "skulltulas", "--dry-run", code=0)
        self.assertTrue(doc["ok"] and doc["changed"] and doc["dry_run"] and doc["backup"] is None)
        self.assertEqual(doc["files"][0], "slot_01/progress.sav")      # (what would be written)
        self.assertEqual((self.save / "slot_01" / "progress.sav").read_bytes(), before)

    def test_give_start_and_copy(self):
        rc, doc = self.run_json("give", "0", "hearts=4", "rupees=120", "bombs=20", code=0)
        self.assertEqual([c.get("give") for c in doc["changes"]], ["hearts", "rupees", "Item_Bomb"])
        self.assertEqual([c["value"] for c in doc["changes"]], [4, 120, 20])
        self.assertEqual(doc["files"], ["slot_00/progress.sav", "slot_00/caption.sav"])
        rc, doc = self.run_json("start", "0", "TestArea/Gate", "--age", "child", code=0)
        self.assertEqual(doc["changes"][0]["start"], "TestArea_Child/Gate")
        self.assertEqual((doc["changes"][0]["age"], doc["changes"][0]["position"]), ("child", [40.0, 5.0, 40.0]))
        rc, doc = self.run_json("copy", "0", "4", code=0)
        self.assertEqual((doc["command"], doc["from"], doc["to"], doc["changed"]), ("copy", "slot_00", "slot_04", True))
        self.assertEqual(doc["files"], ["slot_04/caption.sav", "slot_04/progress.sav"])
        self.assertTrue(os.path.isdir(doc["backup"]))

    def test_every_refusal_has_a_reason_code(self):
        before = {p: p.read_bytes() for p in self.save.rglob("*.sav")}
        self.running.return_value = ["Longshot"]
        doc = self.refused("running", "set", "0", "all")
        self.assertEqual(doc["error"]["games"], ["Longshot"])
        self.running.return_value = []
        self.refused("unknown_target", "set", "0", "skulltulas", "no-such-thing")
        self.refused("unknown_item", "give", "0", "no-such-item")
        self.refused("out_of_range", "give", "0", "hearts=6")
        self.refused("out_of_range", "give", "0", "rupees=201")
        self.refused("out_of_range", "give", "1", "bombs=21")
        self.refused("needs_bag", "give", "2", "bombs=1")
        self.refused("unknown_flag", "set", "0", "flag:No_Such_Flag")
        self.refused("needs_value", "set", "0", "flag:PlayerStatus.CurrentRupee")
        self.refused("unknown_place", "start", "0", "Nowhere/")
        self.refused("wrong_age", "start", "0", "TestArea_Adult/", "--age", "child")
        self.refused("not_loadable", "start", "0", "NoFiles/")
        self.refused("would_overwrite", "copy", "0", "1")
        self.refused("same_slot", "copy", "0", "0")
        self.refused("no_slot", "set", "9", "all")
        self.refused("bad_slot", "set", "first", "all")
        self.assertEqual({p: p.read_bytes() for p in self.save.rglob("*.sav")}, before)
        (self.save / "slot_01" / "progress.sav").write_bytes(make_sav(self.game, revision=REVISION + 1))
        self.refused("other_version", "set", "1", "all")
        (self.save / "slot_01" / "progress.sav").write_bytes(b"not a save " * 20)
        self.refused("damaged", "set", "1", "all")
        self.refused("damaged", "report", "1")
        rc, out, err = self.run_main("--backup-dir", str(self.save / "slot_00"), "set", "0", "all", "--json")
        self.assertEqual(json.loads(out)["error"]["code"], "backup_inside_save")
        rc, out, err = self.run_main("report", "--save", str(self.tmp / "nothing-here"), "--json")
        self.assertEqual(json.loads(out)["error"]["code"], "no_save")

    def test_a_missing_game_and_a_failed_write_have_codes_too(self):
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, {"LONGSHOT_GAME": ""}), contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = editor.main(["--save", str(self.save), "report", "--json"])
        self.assertEqual((code, json.loads(out.getvalue())["error"]["code"], err.getvalue()), (1, "no_game", ""))
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = editor.main(["--game", str(self.tmp), "report", "--json"])
        self.assertEqual(json.loads(out.getvalue())["error"]["code"], "no_game")
        before = {p: p.read_bytes() for p in self.save.rglob("*.sav")}
        real = osf.write_atomic
        calls = []

        def lies(path, data):
            real(path, data[:-1] + bytes([data[-1] ^ 1]) if not calls else data)
            calls.append(path)

        with mock.patch.object(osf, "write_atomic", lies):
            doc = self.refused("write_failed", "set", "0", "skulltulas")
        self.assertTrue(os.path.isdir(doc["error"]["backup"]))
        self.assertEqual({p: p.read_bytes() for p in self.save.rglob("*.sav")}, before)

    def test_items_and_places_as_json(self):
        rc, doc = self.run_json("items", code=0)
        bomb = next(i for i in doc["items"] if i["id"] == "Item_Bomb")
        self.assertEqual((bomb["label"], bomb["category"], bomb["counted"]), ("Item Bomb", "items", True))
        hook = next(i for i in doc["items"] if i["id"] == "Item_Hookshot")
        self.assertEqual((hook["label"], hook["counted"]), ("Hookshot", False))
        self.assertEqual(doc["gives"], ["hearts", "rupees"])
        self.assertEqual(doc["small_keys"], [{"dungeon": "TestTemple", "of": 3}])
        self.assertEqual(doc["hearts"], {"min": 1, "max": 5})
        rc, doc = self.run_json("places", code=0)
        gate = next(p for p in doc["places"] if p["spec"] == "TestArea_Child/Gate")
        self.assertEqual(gate, {"area": "TestArea_Child", "name": "Gate", "default": False, "spec": "TestArea_Child/Gate",
                                "age": "child", "loadable": True})
        default = next(p for p in doc["places"] if p["area"] == "NoFiles")
        self.assertEqual((default["name"], default["default"], default["loadable"], default["age"]), ("(default)", True, False, None))
        rc, doc = self.run_json("places", "Temple", code=0)
        self.assertEqual([p["area"] for p in doc["places"]], ["TestTemple"])

    def test_without_json_the_text_output_is_what_it_was(self):
        code, out, err = self.run_main("set", "0", "skulltulas")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines()[0], "set skulltulas: 2 of 3 changed")
        self.assertTrue(out.splitlines()[1].startswith("  and Gold Skulltula tokens: "))     # (what follows the edit)
        self.assertTrue(out.splitlines()[2].startswith("Backup of the save: "))
        self.assertTrue(out.splitlines()[3].startswith("Read back: "))

    def test_a_reason_code_is_given_where_a_command_refuses_and_never_read_from_the_words(self):
        import ast
        docs = (ROOT / "docs" / "user" / "save-editor.md").read_text(encoding="utf-8")
        documented = set(re.findall(r"`([a-z0-9_]+)`", docs[docs.index("## For programs"):]))
        used = set()
        for name in ("game_savefile.py", "longshot_save_editor.py"):
            source = (ROOT / "scripts" / name).read_text(encoding="utf-8")
            for node in ast.walk(ast.parse(source)):
                if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == "Fail":
                    codes = [k.value for k in node.keywords if k.arg == "code"]
                    self.assertEqual(len(codes), 1, "%s line %d: Fail without a code" % (name, node.lineno))
                    used |= {c.value for c in ast.walk(codes[0]) if isinstance(c, ast.Constant) and isinstance(c.value, str)}
        self.assertNotIn("error", used)           # (the fallback is for what nobody thought of, not for a place that raises)
        self.assertEqual(sorted(used - documented), [], "codes the guide does not list")
        self.assertFalse(hasattr(editor, "error_code"))

    def test_rewording_a_message_does_not_change_its_code(self):
        reworded = mock.patch.object(osf.Fail, "__str__", lambda self: "some other words entirely")
        cases = [("set", "0", "skulltulas", "no-such-thing", "unknown_target"), ("give", "0", "no-such-item", "unknown_item"),
                 ("give", "0", "hearts=6", "out_of_range"), ("give", "2", "bombs=1", "needs_bag"),
                 ("start", "0", "Nowhere/", "unknown_place"), ("copy", "0", "1", "would_overwrite"), ("copy", "0", "0", "same_slot"),
                 ("set", "9", "all", "no_slot"), ("start", "0", "TestArea_Adult/", "--age", "child", "wrong_age"),
                 ("start", "0", "TestArea/", "needs_age")]
        with reworded:
            for *args, code in cases:
                rc, out, err = self.run_main(*args, "--json")
                error = json.loads(out)["error"]
                self.assertEqual((rc, error["code"], error["message"]), (1, code, "some other words entirely"), args)
            self.running.return_value = ["Longshot"]
            rc, out, err = self.run_main("set", "0", "all", "--json")
            self.assertEqual(json.loads(out)["error"]["code"], "running")
            rc, out, err = self.run_main("report", "--save", str(self.tmp / "nothing-here"), "--json")
            self.assertEqual(json.loads(out)["error"]["code"], "no_save")


if __name__ == "__main__":
    unittest.main()
