"""Look into an Ocarina of Time save and change it, outside the game: what each slot has and what it is missing, by name and
area, and the same edits the in-game Debug tools make (flags and whole groups, items, hearts, rupees, where Link starts,
copying a slot). The guide is docs/user/save-editor.md.

    python -I scripts/longshot_save_editor.py --game GAME report [SLOT] [--json] [--missing]
    python -I scripts/longshot_save_editor.py --game GAME set SLOT TARGET...      (make it done / owned / found)
    python -I scripts/longshot_save_editor.py --game GAME clear SLOT TARGET...    (take it away again)
    python -I scripts/longshot_save_editor.py --game GAME give SLOT ITEM[=N] | hearts=N | rupees=N | DUNGEON-keys=N ...
    python -I scripts/longshot_save_editor.py --game GAME start SLOT AREA/NAME [--age child|adult]
    python -I scripts/longshot_save_editor.py --game GAME copy FROM_SLOT TO_SLOT [--overwrite]
    python -I scripts/longshot_save_editor.py --game GAME targets | items | places [FILTER]

GAME is your game folder (the one with its romfs folder), or the RomFS folder: the tool reads what the game has (its flag
list, its items, where things are placed) from your own game files, and ships none of it. The save is Longshot's by default
(--longshot, --profile and --save as in longshot_saves.py). A TARGET is `all`, a category (`skulltulas`), a category and an
area (`skulltulas/KakarikoVillage`), one entry (the ids `report --missing` prints) or `flag:NAME[=VALUE]`: `targets` lists
them. Every command that changes a save refuses while a game runs (--force) and when a file is not what it read (a game saved,
another program wrote, while it worked), copies the save folder to the backup folder first, writes each file whole beside its
place and swaps it in by a rename, reads it back, and puts the backup's files back if that fails.
--dry-run says what would change and writes nothing. Needs zstd: `pip install zstandard`, or Python 3.14.
"""
import argparse
import collections
import datetime
import json
import math
import os
import re
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import longshot_saves as saves   # noqa: E402
import oot_savefile as osf       # noqa: E402

Fail = osf.Fail
murmur3 = osf.murmur3

# the ways the game's data is cut up that these rules rest on (docs/user/save-editor.md says where each comes from)
KEY_BOOL = "Bool64bitKey"
DEFAULT_LANGUAGE = "USen"
PICTURE_AGES = ("child", "adult")


# ------------------------------------------------------------------------------------------------------------ the names
def humanize(identifier):
    """Weapon_Sword_Master -> Weapon Sword Master; KakarikoVillage -> Kakariko Village."""
    text = re.sub(r"([a-z0-9])([A-Z])", r"\1 \2", identifier.replace("_", " "))
    return re.sub(r" +", " ", text).strip()


def area_of(banc):
    """The area a map belongs to: its name without the age and variant the game adds (KakarikoVillage_Adult_Alternative)."""
    return re.sub(r"(_(Child|Adult))?(_Alternative)?$", "", banc)


def msbt_strings(data):
    """{label: text} of an MSBT message file in UTF-8 (this game's), the text's control tags left out."""
    if data[:8] != b"MsgStdBn" or data[0xC] != 0:
        return {}
    e = "<" if data[8:10] == b"\xff\xfe" else ">"
    n = struct.unpack_from(e + "H", data, 0xE)[0]
    o, labels, texts = 0x20, {}, []
    for _ in range(n):
        tag, size = data[o:o + 4], struct.unpack_from(e + "I", data, o + 4)[0]
        body = data[o + 16:o + 16 + size]
        if tag == b"LBL1":
            for i in range(struct.unpack_from(e + "I", body, 0)[0]):
                count, off = struct.unpack_from(e + "II", body, 4 + 8 * i)
                for _ in range(count):
                    length = body[off]
                    labels[body[off + 1:off + 1 + length].decode("utf8", "replace")] = struct.unpack_from(e + "I", body, off + 1 + length)[0]
                    off += 1 + length + 4
        elif tag == b"TXT2":
            count = struct.unpack_from(e + "I", body, 0)[0]
            offs = struct.unpack_from(e + "%dI" % count, body, 4)
            texts = [body[offs[i]:offs[i + 1] if i + 1 < count else len(body)] for i in range(count)]
        o = (o + 16 + size + 15) & ~15
    out = {}
    for label, index in labels.items():
        if index < len(texts):
            raw, text, i = texts[index], bytearray(), 0
            while i < len(raw) and raw[i]:
                if raw[i] == 0x0E:     # a control tag: group, type, parameter size, parameters
                    i += 7 + struct.unpack_from(e + "H", raw, i + 5)[0] if i + 7 <= len(raw) else len(raw)
                elif raw[i] == 0x0F:   # the end of a tag
                    i += 5
                else:
                    text.append(raw[i])
                    i += 1
            out[label] = bytes(text).decode("utf8", "replace").strip()
    return out


class Names:
    """What the game calls things, in the player's language, from the game's own text archive; the identifier when it has no
    text (another language, another game version)."""

    def __init__(self, files, language=None):
        self.text, self.language = {}, None
        archive = None
        for wanted in ([language] if language else [DEFAULT_LANGUAGE, "EUen"]):
            try:
                archive = files.match("Mals", r"%s\.Product\.\d+\.sarc\.zs" % re.escape(wanted))
            except Fail:
                continue
            self.language = wanted
            break
        if archive is None:
            if language:
                try:
                    have = sorted(n.split(".")[0] for n in os.listdir(files.path("Mals")) if n.endswith(".sarc.zs"))
                except OSError:
                    have = []
                raise Fail("the game has no text archive Mals/%s.Product.*.sarc.zs (languages: %s)" % (language, ", ".join(have) or "none"), code="no_language")
            return
        members = files.sarc(archive)
        for member in ("ActorMsg/PouchContent.msbt", "ActorMsg/Enemy.msbt"):
            if member in members:
                self.text.update(msbt_strings(members[member]))

    def of(self, identifier):
        return self.text.get(identifier + "_Name") or humanize(identifier)


# ----------------------------------------------------------------------------------------------------------- the entries
class Entry:
    """One thing a slot can have: an item, a Gold Skulltula, a dungeon's map, a beaten boss, a quest. have(sav) says how
    many of `of` the slot has (None when the file cannot say); put(sav, on) makes it so or takes it away."""
    of = 1

    def __init__(self, cat, area, ident, label):
        self.cat, self.area, self.ident, self.label = cat, area, ident, label

    @property
    def id(self):
        return "/".join(p for p in (self.cat, self.area, self.ident) if p)

    def have(self, sav):
        raise NotImplementedError

    def put(self, sav, on):
        raise NotImplementedError

    def size(self, sav):
        """How many it can have in this save: `of`, or what the save's own state allows (a wallet's size)."""
        return self.of

    def describe(self, sav):
        return None


class FlagEntry(Entry):
    """A Bool flag."""

    def __init__(self, cat, area, ident, label, flag, where=None):
        super().__init__(cat, area, ident, label)
        self.flag, self.where = flag, where

    def have(self, sav):
        return int(bool(sav.get(self.flag))) if sav.has(self.flag) else None

    def put(self, sav, on):
        sav.set(self.flag, bool(on))

    def describe(self, sav):
        return self.where


class KeyEntry(Entry):
    """A placed object the game keeps as one 64-bit key: present in the file's key table when it is done."""

    def __init__(self, cat, area, ident, label, key, where=None):
        super().__init__(cat, area, ident, label)
        self.key, self.where = key, where

    def have(self, sav):
        return int(sav.has_key(self.key)) if sav.keys is not None else None

    def put(self, sav, on):
        (sav.add_key if on else sav.remove_key)(self.key)

    def describe(self, sav):
        return self.where


class CountEntry(Entry):
    """An Int the game counts up (a boss's kills): 1 or more is having it. companions go with it: a boss's heart container and
    boss key (the rest of what the boss fight sets is the game's to write: see docs/user/save-editor.md)."""

    def __init__(self, cat, area, ident, label, flag, companions=()):
        super().__init__(cat, area, ident, label)
        self.flag, self.companions = flag, list(companions)

    def have(self, sav):
        return int((sav.get(self.flag) or 0) >= 1) if sav.has(self.flag) else None

    def put(self, sav, on):
        sav.set(self.flag, max(sav.get(self.flag) or 0, 1) if on else 0)
        for entry in self.companions:
            entry.put(sav, on)


class StepEntry(Entry):
    """A quest: an Enum that walks through its steps. It is done at Complete, or at the last step the game's quest lists (a
    few quests stop there); not started is the first value."""

    def __init__(self, cat, area, ident, label, flag, game, final):
        super().__init__(cat, area, ident, label)
        self.flag, self.game = flag, game
        values = game.enum_values(flag)
        self.done = {murmur3(v) for v in values if v in ("Complete", final)}
        self.finish = "Complete" if "Complete" in values else final

    def have(self, sav):
        return int(sav.get(self.flag) in self.done) if sav.has(self.flag) else None

    def put(self, sav, on):
        if on and self.have(sav):
            return
        sav.set(self.flag, self.finish if on else self.game.enum_values(self.flag)[0])

    def describe(self, sav):
        return self.game.enum_name(self.flag, sav.get(self.flag)) if sav.has(self.flag) else None


class SmallKeys(Entry):
    """A dungeon's small keys: the file counts the keys found (SmallKeyTotalNum) and the ones in hand (SmallKeyNum)."""

    def __init__(self, cat, area, ident, label, held, found, of):
        super().__init__(cat, area, ident, label)
        self.held, self.found, self.of = held, found, of

    def have(self, sav):
        return min(max(sav.get(self.found) or 0, 0), self.of) if sav.has(self.found) else None

    def put(self, sav, on):
        sav.set(self.found, self.of if on else 0)
        sav.set(self.held, self.of if on else 0)

    def describe(self, sav):
        return "%d in hand" % (sav.get(self.held) or 0) if sav.has(self.held) else None


class Hearts(Entry):
    """The hearts Link has: the maximum life in quarter hearts, which the heart containers and the pieces raise."""

    def __init__(self, cat, area, ident, label, life, now, start, most):
        super().__init__(cat, area, ident, label)
        self.life, self.now, self.start, self.of = life, now, start, most

    def have(self, sav):
        return min((sav.get(self.life) or 0) // 4, self.of) if sav.has(self.life) else None

    def put(self, sav, on):
        hearts = self.of if on else self.start
        sav.set(self.life, 4 * hearts)
        if self.now is not None and sav.has(self.now):
            sav.set(self.now, 4 * hearts)

    def describe(self, sav):
        return None


class Rupees(Entry):
    """The rupees Link carries, against what the wallet he has holds."""

    def __init__(self, cat, area, ident, label, flag, caps):
        super().__init__(cat, area, ident, label)
        self.flag, self.caps = flag, caps

    def size(self, sav):
        return self.caps.wallet(sav)

    def have(self, sav):
        return min(sav.get(self.flag) or 0, self.size(sav)) if sav.has(self.flag) else None

    def put(self, sav, on):
        sav.set(self.flag, self.size(sav) if on else 0)


class Item(Entry):
    """An item of the game's pouch: its IsGet flag and its stock, and for the counted ones the cap the bags set."""

    def __init__(self, cat, row, label, get, stock, caps):
        super().__init__(cat, "", row["__RowId"], label)
        self.row, self.get, self.stock, self.caps = row, get, stock, caps
        self.group = row.get("MaxNumGameData")
        self.fixed = row.get("FixedMaxNum")
        self.counted = bool(row.get("PouchStockable")) and (self.group is not None or self.fixed is not None)
        self.of = 1
        self.mirror = None      # (the flag of caption.sav that draws it on the slot card, when there is one)

    def have(self, sav):
        return int(bool(sav.get(self.get))) if sav.has(self.get) else None

    def amount(self, sav):
        return (sav.get(self.stock) or 0) if self.stock is not None and sav.has(self.stock) else None

    def cap(self, sav):
        """How many the pouch holds now: the largest bag of the group Link has (none: 0), or the row's fixed number."""
        if self.fixed is not None:
            return self.fixed
        return self.caps.limit(self.group, sav) if self.group is not None else None

    def put(self, sav, on):
        sav.set(self.get, bool(on))
        if self.stock is not None and sav.has(self.stock):
            if on and not self.amount(sav):
                sav.set(self.stock, min(1, self.cap(sav)) if self.cap(sav) is not None and self.counted else 1)
            elif not on:
                sav.set(self.stock, 0)
        size = self.row.get("AfterExpansionMaxNum")
        for other, get, _ in self.caps.bags.get(self.group, ()) if size else ():
            if (other < size) if on else (other > size):     # (a bigger bag, quiver or wallet keeps the smaller ones, as a real save has them)
                sav.set(get, bool(on))
                stock = self.caps.stock_of.get(get)
                if stock is not None and sav.has(stock):
                    sav.set(stock, 1 if on else 0)
        self.caps.settle(self, sav)

    def set_amount(self, sav, n):
        if not self.counted:
            raise Fail("%s is not counted: give %s, without a number" % (self.label, self.ident), code="out_of_range")
        cap = self.cap(sav)
        if cap is not None and not 0 <= n <= cap:
            raise Fail("%s holds 0 to %d now%s (not %d)" % (self.label, cap, self.caps.needs(self, sav), n), code="needs_bag" if self.caps.needs(self, sav) else "out_of_range")
        sav.set(self.get, n > 0 or bool(sav.get(self.get)))
        if self.stock is None or not sav.has(self.stock):
            raise Fail("%s has no amount in this save" % self.label, code="unsupported_save")
        sav.set(self.stock, n)

    def describe(self, sav):
        n = self.amount(sav)
        return None if n is None or not self.counted else "%d of %s" % (n, self.cap(sav))


class Caps:
    """How many of a counted item the pouch holds: each bag, quiver or wallet row says what it raises its group to
    (AfterExpansionMaxNum); the cap is the largest of the ones Link has. Also the rows that set the magic meter."""

    def __init__(self, game, rows):
        self.game = game
        self.bags = collections.defaultdict(list)   # group -> [(size, IsGet flag, row id)]
        self.magic = []                             # [(meter, IsGet flag)]
        self.stock_of = {}                          # IsGet flag -> the row's StockNum flag
        for row in rows:
            get = game.data.find("IsGet." + row["__RowId"])
            if get is None:
                continue
            if row.get("AfterExpansionMaxNum") and row.get("MaxNumGameData"):
                self.bags[row["MaxNumGameData"]].append((row["AfterExpansionMaxNum"], get, row["__RowId"]))
                self.stock_of[get] = game.data.find("PouchData.%s.StockNum" % row["__RowId"])
            if row.get("MPMax"):
                self.magic.append((row["MPMax"], get))
        self.meter = game.data.find("PlayerStatus.MPMax")
        self.rupees = game.data.find("PlayerStatus.CurrentRupee")

    def wallet(self, sav):
        """What Link's wallet holds: the largest wallet he has."""
        return self.limit("Rupee", sav)

    def limit(self, group, sav):
        held = [size for size, get, _ in self.bags.get(group, ()) if sav.get(get)]
        return max(held) if held else 0

    def needs(self, item, sav):
        if item.group is None or self.limit(item.group, sav):
            return ""
        smallest = min(self.bags.get(item.group, [(0, None, "")]), key=lambda b: b[0])[2]
        return " (no %s: give %s first)" % (humanize(item.group).lower() + " bag", smallest) if smallest else ""

    def settle(self, item, sav):
        """After an item changed: the magic meter follows the magic rows Link has."""
        if self.meter is not None and sav.has(self.meter) and any(get == item.get for _, get in self.magic):
            sav.set(self.meter, max([m for m, get in self.magic if sav.get(get)] or [0]))


# ------------------------------------------------------------------------------------------------------- the catalogue
CATEGORY_TITLES = collections.OrderedDict([
    ("equipment", "Equipment"), ("items", "Items"), ("masks", "Masks"), ("upgrades", "Upgrades"), ("songs", "Songs"),
    ("quest", "Quest items"), ("hearts", "Hearts"), ("heart-containers", "Heart containers"),
    ("heart-pieces", "Heart pieces"), ("rupees", "Rupees"), ("chests", "Chests opened"), ("skulltulas", "Gold Skulltulas"),
    ("beans", "Magic bean soils planted"), ("big-poes", "Big Poes defeated"), ("gossip-stones", "Gossip stones played to"),
    ("dungeons", "Dungeon maps, compasses and boss keys"), ("small-keys", "Small keys"), ("bosses", "Bosses beaten"),
    ("enemies", "Hall of Fallen Foes (enemies defeated)"),
    ("story", "Story"), ("side-quests", "Side quests"), ("mini-games", "Mini-games"),
])
# what the game's RSDB/Challenge calls its two kinds of quest (the hash of the word; no other kind is named)
QUEST_KIND = {murmur3("Main"): "story", murmur3("Sub"): "side-quests"}
# the sisters of the Spirit Temple count as the boss they become; a boss's hands and halves are not bosses of their own
BOSS_PARTS = ("Koume", "Kotake")
ITEM_FAMILIES = (("Item_Melody_", "songs"), ("Item_Stone_", "quest"), ("Item_Medal_", "quest"), ("Item_Token_", "quest"),
                 ("Item_AgonyStone", "quest"))
ITEM_ROWS = ("Item_", "Weapon_", "Armor_")   # (the other rows of the game's pouch table are things that lie about: Obj_, Shop_ ...)
# a gossip stone keeps BlewOcarinaByGossipStone.GOSSIP_<ZONE>_<NN>: the zone is the map's name in capitals, except these two (the
# market's stones, and the lake's, which stand in Hyrule Field's map); the maps' stones carry no number, so the tool tries them
GOSSIP_ZONES = {"HYRULE_MARKET": "Market", "LAKE_HYLIA": "LakeHylia"}
GOSSIP_MOST = 20


class Category:
    def __init__(self, ident):
        self.id, self.title, self.entries = ident, CATEGORY_TITLES[ident], []
        self.counted = ident != "mini-games"     # (they go back to Ready each time: listed, never part of 100%)

    def areas(self):
        out = collections.OrderedDict()
        for e in self.entries:
            out.setdefault(e.area, []).append(e)
        return out


class Placements:
    """The actors the game places in its maps (Banc/<folder>/<map>_Dynamic and _Static): what each map holds."""

    def __init__(self, files):
        self.files, self.folder = files, {}
        base = files.path("Banc")
        if not os.path.isdir(base):
            raise Fail("the game folder %s has no Banc folder (the maps' placements)" % files.root, code="no_game")
        for d in sorted(os.listdir(base)):
            if os.path.isdir(os.path.join(base, d)):
                for n in os.listdir(os.path.join(base, d)):
                    m = re.fullmatch(r"(.+)_(Dynamic|Static)\.bcett\.byml\.zs", n)
                    if m:
                        self.folder[m.group(1)] = d
        self._cache = {}

    def actors(self, banc):
        if banc not in self._cache:
            out = []
            for kind in ("Dynamic", "Static"):
                rel = "Banc/%s/%s_%s.bcett.byml.zs" % (self.folder[banc], banc, kind)
                if self.files.exists(rel):
                    out += self.files.byml(rel).get("Actors", [])
            self._cache[banc] = out
        return self._cache[banc]

    def all(self):
        for banc in sorted(self.folder):
            if self.folder[banc] != "DreamWorld":    # (the boss rush's copies of the boss rooms)
                for actor in self.actors(banc):
                    yield banc, actor


class Game:
    """Everything the tool reads of the player's game folder."""

    def __init__(self, path, language=None):
        self.files = osf.GameFiles(path)
        self.data = osf.GameData(self.files)
        self.language = language
        self._names = self._place = self._catalogue = None

    # (the GameData's own methods, for the entries)
    def enum_values(self, h):
        return self.data.enum_values(h)

    def enum_name(self, h, v):
        return self.data.enum_name(h, v)

    @property
    def names(self):
        if self._names is None:
            self._names = Names(self.files, self.language)
        return self._names

    @property
    def placements(self):
        if self._place is None:
            self._place = Placements(self.files)
        return self._place

    def rows(self, table):
        return self.files.byml(self.files.match("RSDB", r"%s\.Product\.\d+\.rstbl\.byml\.zs" % table))

    @property
    def catalogue(self):
        if self._catalogue is None:
            self._catalogue = Catalogue(self)
        return self._catalogue


class Catalogue:
    """What a slot can have, read from the game: each category's entries and how each is told apart in the save."""

    def __init__(self, game):
        self.game = game
        self.cats = collections.OrderedDict((c, Category(c)) for c in CATEGORY_TITLES)
        self.by_id = {}
        self.caps = None
        self.dungeons = {}          # dungeon name -> {"struct": hash, "map": flag, ...}
        self.notes = []
        self.items(game)
        self.placed(game)
        self.quests(game)
        self.status(game)
        for cat in self.cats.values():
            for e in cat.entries:
                self.by_id[e.id.lower()] = e
        self.item_of = {e.ident: e for c in self.cats.values() for e in c.entries if isinstance(e, Item)}
        self.cats = collections.OrderedDict((k, c) for k, c in self.cats.items() if c.entries)

    # -- the pouch: equipment, items, masks, upgrades, songs, quest items
    def items(self, game):
        data = game.data
        rows = game.rows("PouchActorInfo")
        self.caps = Caps(game, rows)
        for row in rows:
            name = row["__RowId"]
            if not name.startswith(ITEM_ROWS) or name.startswith(("Item_Dungeon_", "Pouch_")) or "Bundle" in name:
                continue          # (a pickup, a shop's bundle or a dungeon's own item: not something Link keeps)
            get = data.find("IsGet." + name)
            stock = data.find("PouchData.%s.StockNum" % name)
            family = next((c for pre, c in ITEM_FAMILIES if name.startswith(pre)), None)
            bottle = row.get("PouchSpecialDeal") == "Bottle" or row.get("BottleItem")
            if name == "Item_Bottle" and stock is None and row.get("AssignableItem"):
                stock = data.find("PouchData.%s.StockNum" % row["AssignableItem"])
            if get is None or stock is None and not (family or bottle):
                continue          # (the game keeps no stock of it: a pickup, or a marker nothing gives)
            if data.entry(get).get("DefaultValue") or "Amiibo" in name or name.endswith(("_Base", "_Normal")):
                continue          # (Link starts with it, or nothing in the game gives it)
            cat = family
            if cat is None:
                if row.get("AfterExpansionMaxNum") or "Gauntlet" in name or "Scale" in name or "FairyBless" in name:
                    cat = "upgrades"
                elif "_Mask_" in name:
                    cat = "masks"
                elif row.get("PouchCategory") in ("Weapon", "Shield", "Armor", "Boot") and row.get("PouchTabCategory") == "Equipment":
                    cat = "equipment"
                else:
                    cat = "items"
            item = Item(cat, row, game.names.of(name), get, stock, self.caps)
            item.mirror = data.find("CaptionData.Item." + name)
            self.cats[cat].entries.append(item)
        for cat in ("equipment", "items", "masks", "upgrades", "songs", "quest"):
            self.cats[cat].entries.sort(key=lambda e: e.label.lower())

    # -- what the maps place: Gold Skulltulas, heart containers and pieces, dungeon contents
    def placed(self, game):
        data = game.data
        keyflag = {e["Hash"] for h, (tn, e) in data.flags.items() if tn == KEY_BOOL}
        skull, containers, anchors, dungeon = {}, {}, {}, collections.defaultdict(lambda: collections.Counter())
        keys_by, chests, beans, poes = collections.defaultdict(set), {}, {}, {}
        for banc, a in game.placements.all():
            gy, dyn, hs = a.get("Gyaml", ""), a.get("Dynamic") or {}, a.get("Hash")
            where = ", ".join("%.0f" % v for v in (a.get("Translate") or ())[:3])
            if gy.startswith("Obj_SmallFarm") and data.find("IsPlantedMagicBean_SmallFarm.%d" % hs) is not None:
                beans.setdefault(hs, (banc, where))      # (a soil a bean is planted in: a flag named by the placement's hash)
            if gy == "Enemy_Poe_Big" and dyn.get("PoeBig_IsCleared") and data.find(dyn["PoeBig_IsCleared"]) is not None:
                poes.setdefault(dyn["PoeBig_IsCleared"], (banc, where))
            if gy.startswith("Obj_TBox") and hs not in chests and data.find("IsTreasureBoxOpen.%d" % hs) is not None:
                chests[hs] = (banc, where, dyn.get("Drop__DropActor", ""), dyn.get("DefaultDungeonRoomIndex"))
            if gy == "Enemy_Skulltula_Gold" and hs in keyflag:
                skull.setdefault(hs, (banc, where))
            elif gy == "Obj_Heart_Container" and hs in keyflag:
                containers.setdefault(hs, (banc, where))
            elif gy == "HeartPieceAnchor":
                path = dyn.get("HeartPieceAnchor_GameDataPath")
                ref = [l["Dst"] for l in a.get("Links", ()) if l.get("Src") == hs]
                ident = ("flag", path) if path else ("actor", ref[0]) if ref else ("anchor", hs)
                anchors.setdefault(ident, (banc, where))
            drop, dungeon_name = dyn.get("Drop__DropActor", ""), area_of(banc)
            for what in ("Map", "Compass", "BossKey"):
                if drop == "Item_Dungeon_" + what:
                    dungeon[dungeon_name][what] += 1
            if drop == "Item_Dungeon_SmallKey" or gy == "Obj_Dungeon_SmallKey":
                keys_by[dungeon_name].add(("a", hs))
            for source in (gy, drop):
                m = re.fullmatch(r"Obj_Dungeon_SmallKey_(.+)", source)
                if m:
                    keys_by[dungeon_name].add(("n", m.group(1)))
        # Gold Skulltulas: one key each; the game places the same one in the child's and the adult's map
        by_area = collections.defaultdict(list)
        for hs, (banc, where) in skull.items():
            by_area[area_of(banc)].append((hs, where))
        for area in sorted(by_area):
            for i, (hs, where) in enumerate(sorted(by_area[area], key=lambda t: t[1]), 1):
                self.cats["skulltulas"].entries.append(
                    KeyEntry("skulltulas", area, str(i), "Gold Skulltula %d in %s (at %s)" % (i, humanize(area), where), hs, where))
        # hearts: the container each boss leaves, and the pieces the game marks on its map
        life = data.find("PlayerStatus.MaxLife")
        self.hearts = {"life": life, "start": (data.entry(life).get("DefaultValue") or 0) // 4 if life else 0,
                       "containers": len(containers), "pieces": len(anchors)}
        self.hearts["max"] = self.hearts["start"] + self.hearts["containers"] + self.hearts["pieces"] // 4
        if life is not None:
            self.cats["hearts"].entries.append(Hearts("hearts", "", "hearts", "Hearts", life, data.find("PlayerStatus.Life"),
                                                      self.hearts["start"], self.hearts["max"]))
        for i, (hs, (banc, where)) in enumerate(sorted(containers.items(), key=lambda t: (area_of(t[1][0]), t[1][1])), 1):
            self.cats["heart-containers"].entries.append(KeyEntry("heart-containers", area_of(banc), str(i),
                                                                  "Heart container in %s" % humanize(area_of(banc)), hs, where))
        if data.find("PlayerStatus.CurrentRupee") is not None:
            self.cats["rupees"].entries.append(Rupees("rupees", "", "rupees", "Rupees", data.find("PlayerStatus.CurrentRupee"), self.caps))
        by_area = collections.defaultdict(list)
        for ident, (banc, where) in anchors.items():
            by_area[area_of(banc)].append((ident, where))
        for area in sorted(by_area):
            for i, (ident, where) in enumerate(sorted(by_area[area], key=lambda t: str(t[0])), 1):
                label = "Heart piece %d in %s" % (i, humanize(area))
                chest = data.find("IsTreasureBoxOpen.%d" % ident[1]) if ident[0] == "actor" else None
                if ident[0] == "flag" and data.find(ident[1]) is not None:
                    e = FlagEntry("heart-pieces", area, str(i), label + " (%s)" % humanize(ident[1]), data.find(ident[1]))
                elif chest is not None:
                    e = FlagEntry("heart-pieces", area, str(i), label + " (in a chest)", chest, where)
                elif ident[0] == "actor" and ident[1] in keyflag:
                    e = KeyEntry("heart-pieces", area, str(i), label, ident[1], where)
                else:
                    continue          # (a marker that names no flag of the game's list)
                self.cats["heart-pieces"].entries.append(e)
        # chests: the game keeps each as IsTreasureBoxOpen.<the placement's Hash>; the one it holds is what the placement drops
        by_area = collections.defaultdict(list)
        for hs, (banc, where, drop, room) in chests.items():
            by_area[area_of(banc)].append((room if room is not None else -1, where, hs, drop))
        for area in sorted(by_area):
            for i, (room, where, hs, drop) in enumerate(sorted(by_area[area]), 1):
                content = (game.names.text.get(drop + "_Name") or humanize(re.sub(r"^(TBox|Item)_", "", drop))) if drop else "empty"
                e = FlagEntry("chests", area, str(i), "Chest %d in %s (%s)" % (i, humanize(area), content),
                              data.find("IsTreasureBoxOpen.%d" % hs), "room %s at %s" % (room, where))
                e.holds = drop
                self.cats["chests"].entries.append(e)
        # magic bean soils, Big Poes and gossip stones: one flag each
        for kind, found, label, flag in (("beans", beans, "Magic bean soil", "IsPlantedMagicBean_SmallFarm.%d"),
                                         ("big-poes", poes, "Big Poe", "%s")):
            by_area = collections.defaultdict(list)
            for ident, (banc, where) in found.items():
                by_area[area_of(banc)].append((where, ident))
            for area in sorted(by_area):
                for i, (where, ident) in enumerate(sorted(by_area[area]), 1):
                    self.cats[kind].entries.append(FlagEntry(kind, area, str(i), "%s %d in %s" % (label, i, humanize(area)),
                                                             data.find(flag % ident), where))
        snake = lambda t: re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", t).upper()
        zones = dict(GOSSIP_ZONES, **{snake(area_of(b)): area_of(b) for b in game.placements.folder})
        for zone in sorted(zones, key=lambda z: zones[z]):
            for n in range(1, GOSSIP_MOST + 1):
                f = data.find("BlewOcarinaByGossipStone.GOSSIP_%s_%02d" % (zone, n))
                if f is not None:
                    self.cats["gossip-stones"].entries.append(FlagEntry(
                        "gossip-stones", zones[zone], str(n), "Gossip stone %d in %s" % (n, humanize(zones[zone])), f))

        # dungeons: the struct of each dungeon names the flags of its map, compass, boss key and keys
        member = {n: murmur3(n) for n in ("IsGetMap", "IsGetCompass", "IsGetBossKey", "SmallKeyNum", "SmallKeyTotalNum")}
        structs = {h: data.struct_members(h) for h, (tn, e) in data.flags.items()
                   if tn == "Struct" and member["IsGetMap"] in {m["Hash"] for m in e.get("DefaultValue", ())}}
        names = {murmur3("DungeonInfo." + area_of(b)): area_of(b) for b in game.placements.folder}
        for h in sorted(structs, key=lambda h: names.get(h, "~%08x" % h)):
            name = names.get(h) or "Dungeon %08x" % h
            members = structs[h]
            for key, what in (("IsGetMap", "Map"), ("IsGetCompass", "Compass"), ("IsGetBossKey", "BossKey")):
                if dungeon[name][what] and member[key] in members:
                    label = "%s: %s" % (humanize(name), {"Map": "map", "Compass": "compass", "BossKey": "boss key"}[what])
                    self.cats["dungeons"].entries.append(FlagEntry("dungeons", name, what.lower(), label, members[member[key]]))
            total = len(keys_by[name])
            if total and member["SmallKeyNum"] in members and member["SmallKeyTotalNum"] in members:
                self.cats["small-keys"].entries.append(SmallKeys(
                    "small-keys", name, "keys", "%s: small keys" % humanize(name), members[member["SmallKeyNum"]],
                    members[member["SmallKeyTotalNum"]], total))
            self.dungeons[name] = members
        # bosses: the kill counters of the bosses placed in the dungeons and Ganon's castle
        seen = set()
        for banc, a in game.placements.all():
            gy = a.get("Gyaml", "")
            m = re.fullmatch(r"Enemy_DungeonBoss_([A-Za-z]+)", gy)
            if m and m.group(1) not in BOSS_PARTS and m.group(1) not in seen:
                flag = data.find("DefeatedEnemyNum." + gy)
                if flag is not None:
                    seen.add(m.group(1))
                    area = area_of(banc)
                    companions = [e for e in self.cats["heart-containers"].entries if e.area == area]
                    companions += [e for e in self.cats["dungeons"].entries if e.area == area and e.ident == "bosskey"]
                    self.cats["bosses"].entries.append(
                        CountEntry("bosses", area, m.group(1), game.names.of(gy), flag, companions))
        self.cats["bosses"].entries.sort(key=lambda e: (e.area, e.ident))
        # the Hall of Fallen Foes: one statue for each enemy the game counts the defeats of (the bosses are the ones above)
        done = set()
        for a in game.placements.actors("EnemyMuseum") if "EnemyMuseum" in game.placements.folder else ():
            gy = a.get("Gyaml", "")
            if gy.endswith("_Dictionary") and not gy.startswith("Enemy_DungeonBoss") and gy[:-11] not in done:
                done.add(gy[:-11])
                flag = data.find("DefeatedEnemyNum." + gy[:-11])
                if flag is not None:
                    self.cats["enemies"].entries.append(CountEntry("enemies", "", gy[:-11], game.names.of(gy[:-11]), flag))
        self.cats["enemies"].entries.sort(key=lambda e: e.label.lower())

    # -- the quests (RSDB/Challenge): each has an Enum flag Step_<name> that ends in Complete
    def quests(self, game):
        for row in game.rows("Challenge"):
            name = row["__RowId"].rsplit("/", 1)[-1].split(".")[0]
            flag = game.data.find("Step_" + name)
            if flag is None or not game.enum_values(flag):
                continue
            kind = QUEST_KIND.get(row.get("Category"), "mini-games")
            self.cats[kind].entries.append(StepEntry(kind, "", name, humanize(re.sub(r"^(SubEvent|Mini[Gg]ame)_", "", name)), flag, game,
                                                     (row.get("Steps") or [{}])[-1].get("Name")))
        for kind in ("story", "side-quests", "mini-games"):
            self.cats[kind].entries.sort(key=lambda e: e.ident)

    # -- the status flags the tool reads and writes by name
    def status(self, game):
        find = game.data.find
        self.flags = {n: find(n) for n in (
            "PlayerStatus.MaxLife", "PlayerStatus.Life", "PlayerStatus.CurrentRupee", "Sequence_CurrentBanc",
            "Sequence_IsChildhood", "PlayerStatus.SavePos", "PlayerStatus.SavePosRadY", "System_CurrentBancIndex",
            "Player_Pos_For_Map", "Player_Rot_For_Map", "IsGameClear", "PouchData.Item_Token_Gold.StockNum",
            "IsGet.Item_Token_Gold", "PouchData.Obj_Heart_Piece.StockNum")}

    def category(self, ident):
        if ident not in self.cats:
            raise Fail("no category %r (see: targets): %s" % (ident, ", ".join(self.cats)), code="unknown_target")
        return self.cats[ident]

    def find(self, item):
        """The one item a name stands for: its row id or what the game calls it, in any case and without spaces, dashes or
        apostrophes (a plural too), or a part of either."""
        norm = lambda t: re.sub(r"[^a-z0-9]", "", t.lower())
        every = [e for c in self.cats.values() for e in c.entries if isinstance(e, Item)]
        for text in dict.fromkeys([norm(item), norm(item).rstrip("s")]):
            for hit in (lambda e: text in (norm(e.ident), norm(e.label), norm(re.sub(r"^(Item|Weapon|Armor)_", "", e.ident))),
                        lambda e: text and (text in norm(e.ident) or text in norm(e.label))):
                hits = [e for e in every if hit(e)]
                if len(hits) == 1:
                    return hits[0]
                if len(hits) > 1:
                    raise Fail("%r is %d items: %s" % (item, len(hits), ", ".join(e.ident for e in hits[:8])), code="ambiguous_item")
        raise Fail("no item called %r (see: items)" % item, code="unknown_item")

    def select(self, target):
        """The entries a TARGET names: all, a category, a category and area, one entry id."""
        t = target.strip().strip("/").lower()
        if t == "all":
            return [e for c in self.cats.values() if c.counted for e in c.entries]     # (the mini-games are asked for by name)
        if t in self.by_id:
            return [self.by_id[t]]
        parts = t.split("/")
        if parts[0] in {k.lower() for k in self.cats}:
            cat = next(c for k, c in self.cats.items() if k.lower() == parts[0])
            if len(parts) == 1:
                return list(cat.entries)
            hits = [e for e in cat.entries if e.area.lower() == "/".join(parts[1:])]
            if hits:
                return hits
        try:
            return [self.find(target)]     # (an item by its row id or its name)
        except Fail:
            raise Fail("nothing called %r (see: targets)" % target, code="unknown_target") from None


# --------------------------------------------------------------------------------------------------------------- slots
class Slot:
    """One slot of a save folder: its progress.sav and caption.sav, read."""

    def __init__(self, folder, number, game):
        self.folder, self.number, self.game = folder, number, game
        self.dir = os.path.join(folder, "slot_%02d" % number)
        self.progress = SaveFileOrNone(os.path.join(self.dir, "progress.sav"), game)
        self.caption = SaveFileOrNone(os.path.join(self.dir, "caption.sav"), game)

    @property
    def name(self):
        return "slot_%02d" % self.number

    def snapshot(self):
        """{path: what the file held when it was read, None for a file that was not there}: what an edit of this slot is made from."""
        return {os.path.join(self.dir, name): None if sav is None else sav.original
                for name, sav in (("progress.sav", self.progress), ("caption.sav", self.caption))}


def SaveFileOrNone(path, game):
    return osf.SaveFile.read(path, game.data) if os.path.isfile(path) else None


def slot_numbers(folder):
    return sorted(int(n[5:]) for n in saves.slots(folder) if os.path.isfile(os.path.join(folder, n, "progress.sav")))


def parse_slot(text):
    m = re.fullmatch(r"(?:slot_)?(\d{1,3})", str(text).strip().lower())
    if not m:
        raise Fail("%r is not a slot: 0, 03 or slot_03" % text, code="bad_slot")
    return int(m.group(1))


# ----------------------------------------------------------------------------------------------------------- the report
CLOCK_SECONDS = 0xEF10B80F     # the world manager's clock: the day in the high 32 bits, the second of the day in the low 32
CAPTION_DATE = ("Year", "Month", "Day", "Hour", "Minute", "Second")


def slot_info(game, cat, slot):
    """What a slot is, as a dict: place, hearts, rupees, the day and time in the game, when it was saved."""
    st = cat.flags
    sav, cap = slot.progress, slot.caption
    info = {"slot": slot.name}
    problem = sav.revision_problem()
    if problem:
        info["problem"] = problem
    get = lambda f, d=None: sav.get(f, d) if f is not None else d
    banc = get(st["Sequence_CurrentBanc"], "")
    info["place"] = {"area": banc, "name": humanize(area_of(banc)) if banc else None}
    info["age"] = None if st["Sequence_IsChildhood"] is None else ("child" if get(st["Sequence_IsChildhood"], True) else "adult")
    info["hearts"] = (get(st["PlayerStatus.MaxLife"], 0) or 0) / 4
    info["rupees"] = get(st["PlayerStatus.CurrentRupee"], 0)
    clock = sav.get(CLOCK_SECONDS) if sav.has(CLOCK_SECONDS) else None
    info["clock"] = None if clock is None else "day %d %02d:%02d" % (clock >> 32, (clock & 0xFFFFFFFF) // 3600,
                                                                     (clock & 0xFFFFFFFF) % 3600 // 60)
    info["cleared"] = bool(get(st["IsGameClear"], False))
    saved = None
    if cap is not None:
        parts = [cap.get(murmur3("CaptionData.Date." + k)) for k in CAPTION_DATE]
        if all(p is not None for p in parts) and parts[0]:
            saved = "%04d-%02d-%02d %02d:%02d" % tuple(parts[:5])
    info["saved"] = saved
    return info


def evaluate(game, cat, slot):
    """The report of one slot: for every category, how many it has of how many, and what is missing."""
    sav = slot.progress
    out = slot_info(game, cat, slot)
    rows, complete, missing_total = [], True, 0
    for c in cat.cats.values():
        have = of = 0
        unreadable, missing, areas = [], [], collections.OrderedDict()
        for e in c.entries:
            h, size = e.have(sav), e.size(sav)
            if h is None:
                unreadable.append({"id": e.id, "label": e.label, "area": e.area})
                continue
            a = areas.setdefault(e.area, [0, 0])
            have, of = have + h, of + size
            a[0], a[1] = a[0] + h, a[1] + size
            if h < size:
                missing.append({"id": e.id, "label": e.label, "area": e.area, "have": h, "of": size, "note": e.describe(sav)})
        row = {"id": c.id, "title": c.title, "have": have, "of": of, "note": None,
               "areas": [{"area": k, "have": v[0], "of": v[1]} for k, v in areas.items() if k],
               "missing": missing, "unreadable": unreadable}
        if c.counted and row["have"] < row["of"]:
            complete = False
            missing_total += row["of"] - row["have"]
        row["counted"] = c.counted
        if not c.counted:
            row["note"] = "not counted for 100%: they go back to the start each time"
        rows.append(row)
    out["categories"] = rows
    out["complete"] = complete
    out["missing_total"] = missing_total
    return out


def render(report, missing_only=False):
    """The text of one slot's report."""
    if report.get("unreadable"):
        return "%s: cannot be read: %s" % (report["slot"], report["unreadable"])
    lines = []
    head = "%s: %s Link in %s" % (report["slot"], report["age"] or "?", report["place"]["name"] or "an unknown place")
    bits = ["%g hearts" % report["hearts"], "%s rupees" % report["rupees"]]
    if report.get("clock"):
        bits.append("clock " + report["clock"])
    if report.get("saved"):
        bits.append("saved " + report["saved"])
    if report.get("cleared"):
        bits.append("game cleared")
    lines.append(head + "; " + ", ".join(bits))
    if report.get("problem"):
        lines.append("  ! " + report["problem"])
    lines.append("  " + ("100%: nothing is missing" if report["complete"] else "%d missing" % report["missing_total"]))
    for c in report["categories"]:
        if not c["of"] and not c["unreadable"]:
            continue
        done = c["have"] >= c["of"]
        if missing_only and (done or not c.get("counted", True)):
            continue
        lines.append("  %-38s %s of %s%s" % (c["title"], c["have"], c["of"], "" if not c.get("note") else "   (%s)" % c["note"]))
        if not done:
            for a in c["areas"]:
                if a["have"] < a["of"]:
                    lines.append("      %-34s %d of %d" % (humanize(a["area"]), a["have"], a["of"]))
            for m in c["missing"]:
                lines.append("      - %s  [%s]" % (m["label"], m["id"]) + ("" if not m.get("note") else "  " + str(m["note"])))
        for m in c["unreadable"]:
            lines.append("      ? %s  [%s]: the file does not say" % (m["label"], m["id"]))
    return "\n".join(lines)


# ------------------------------------------------------------------------------------------------------------- editing
# the version of the JSON this tool prints (--json): raised when a key is taken away or changes meaning, never for a key added
SCHEMA = 1
class Edit:
    """What one command did: the lines it says (said) and the same as data (changes)."""

    def __init__(self, folder, game):
        self.folder, self.game, self.said, self.changes = folder, game, [], []

    def say(self, text):
        self.said.append(text)

    def record(self, **what):
        self.changes.append(what)


def sync_caption(cat, slot):
    """The slot-select card shows the hearts and rupees: write them the same as the progress file holds them."""
    cap, sav = slot.caption, slot.progress
    if cap is None:
        return
    for name, flag in (("CaptionData.MaxLife", "PlayerStatus.MaxLife"), ("CaptionData.Life", "PlayerStatus.Life"),
                       ("CaptionData.CurrentRupee", "PlayerStatus.CurrentRupee")):
        h, v = murmur3(name), sav.get(cat.flags[flag]) if cat.flags[flag] is not None else None
        if cap.has(h) and v is not None:
            cap.set(h, v)
    for e in (e for c in cat.cats.values() for e in c.entries if isinstance(e, Item) and e.mirror is not None):
        if cap.has(e.mirror) and sav.has(e.get):
            cap.set(e.mirror, bool(sav.get(e.get)))


def counts(cat, sav):
    """How many Gold Skulltulas, heart containers and heart pieces the slot has (what follow() keeps the pouch and hearts to)."""
    return {k: sum(e.have(sav) or 0 for e in cat.cats[k].entries) if k in cat.cats else 0
            for k in ("skulltulas", "heart-containers", "heart-pieces")}


def follow(cat, sav, edit, before, opened):
    """What the game itself writes when Link takes one of these, after an edit changed them: a token for each Gold Skulltula
    killed; the hearts and the pouch's pieces for the heart containers and pieces (4 pieces make a heart); the item a chest
    holds, for a chest opened. Only what this command changed is followed (a hand-made count is otherwise left as it is)."""
    now, f = counts(cat, sav), cat.flags
    token, got = f["PouchData.Item_Token_Gold.StockNum"], f["IsGet.Item_Token_Gold"]
    if now["skulltulas"] != before["skulltulas"] and token is not None and sav.has(token):
        was = sav.get(token)
        sav.set(token, now["skulltulas"])
        if got is not None and sav.has(got):
            sav.set(got, now["skulltulas"] > 0)
        edit.say("  and Gold Skulltula tokens: %s -> %d" % (was, now["skulltulas"]))
        edit.record(follows="skulltulas", flag="PouchData.Item_Token_Gold.StockNum", before=was, after=now["skulltulas"])
    life, pieces = f["PlayerStatus.MaxLife"], f["PouchData.Obj_Heart_Piece.StockNum"]
    if (now["heart-containers"], now["heart-pieces"]) != (before["heart-containers"], before["heart-pieces"]) \
            and life is not None and sav.has(life):
        was = sav.get(life)
        sav.set(life, 4 * (cat.hearts["start"] + now["heart-containers"] + now["heart-pieces"] // 4))
        now_life = f["PlayerStatus.Life"]
        if now_life is not None and sav.has(now_life):     # (a heart won fills the hearts, as the game does; one taken away caps them)
            sav.set(now_life, sav.get(life) if sav.get(life) > was else min(sav.get(now_life), sav.get(life)))
        if pieces is not None and sav.has(pieces):
            sav.set(pieces, now["heart-pieces"] % 4)
        edit.say("  and hearts: %g -> %g, %d piece(s) toward the next" % (was / 4, sav.get(life) / 4, now["heart-pieces"] % 4))
        edit.record(follows="hearts", flag="PlayerStatus.MaxLife", before=was, after=sav.get(life))
    for e in opened:
        item = cat.item_of.get(getattr(e, "holds", ""))
        if item is not None and not item.have(sav):
            item.put(sav, True)
            edit.say("  and %s, which %s holds" % (item.label, e.id))
            edit.record(follows=e.id, item=item.ident)


def do_targets(game, slot, edit, targets, on):
    cat = game.catalogue
    sav = slot.progress
    changed, start, opened = 0, counts(cat, sav), []
    for target in targets:
        if target.lower().startswith("flag:"):
            name, _, text = target[5:].partition("=")
            h = game.data.hash_of(name)
            if not sav.has(h):
                raise Fail("%s is not a flag of this save (the game's flag list has %s)"
                           % (name, "it, but the file does not" if h in game.data else "no such flag"), code="unknown_flag")
            if not text and sav.type(h) != "Bool":
                raise Fail("%s is a %s flag: give its value, flag:%s=VALUE" % (name, sav.type(h), name), code="needs_value")
            value = parse_value(game, sav, h, text, name) if text else on
            before = sav.get(h)
            sav.set(h, value)
            edit.say("%s: %s -> %s" % (name, before, sav.get(h)))
            edit.record(target=target, before=before, after=sav.get(h))
            changed += before != sav.get(h)
            continue
        entries = cat.select(target)
        n = 0
        for e in entries:
            was = e.have(sav)
            e.put(sav, on)
            n += was != e.have(sav)
            if on and not was and e.have(sav) and getattr(e, "holds", None):
                opened.append(e)
        changed += n
        edit.say("%s %s: %d of %d changed" % ("set" if on else "clear", target, n, len(entries)))
        edit.record(target=target, entries=len(entries), changed=n)
    follow(cat, sav, edit, start, opened)
    return changed


def number(text, what):
    """The whole number a command line gave for `what`, or a refusal (bad_value): int() alone raises ValueError."""
    try:
        return int(text)
    except ValueError:
        raise Fail("%s: %r is not a whole number" % (what, text), code="bad_value") from None


def parse_value(game, sav, h, text, name):
    """The value `text` stands for, for the flag h called `name`: a refusal (bad_value) when it is not one the type takes."""
    tn = sav.type(h)
    try:
        if tn == "Bool":
            return text.lower() in ("1", "true", "yes", "on")
        if tn in ("Int", "UInt", "UInt64", "Int64"):
            return int(text, 0)
        if tn == "Float":
            return float(text)
        if tn == "Vector3":
            return tuple(float(v) for v in text.split(","))        # (SaveFile.set refuses a vector that is not three numbers)
        if tn in ("IntArray", "UIntArray", "EnumArray"):
            i, _, v = text.partition(":")
            return int(i), (v if tn == "EnumArray" and not v.lstrip("-").isdigit() else int(v, 0))
        if tn == "Enum" and re.fullmatch(r"\d+|0x[0-9a-fA-F]+", text):
            return int(text, 0)
    except ValueError:
        raise Fail("%s is a %s flag: %r is not a value it takes%s"
                   % (name, tn, text, " (an element: INDEX:VALUE, as 1:7)" if tn.endswith("Array") else ""), code="bad_value") from None
    return text


def do_give(game, slot, edit, gives):
    cat = game.catalogue
    sav = slot.progress
    for g in gives:
        key, _, n = g.partition("=")
        low = key.lower()
        if low == "hearts":
            entries = cat.cats["hearts"].entries if "hearts" in cat.cats else []
            if not entries or not n:
                raise Fail("give hearts=N" if entries else "this game's flag list has no hearts flag", code="needs_value" if entries else "unsupported_save")
            e, hearts = entries[0], number(n, "hearts")
            if not 1 <= hearts <= e.of:
                raise Fail("hearts: 1 to %d (%d to start, %d heart containers, %d heart pieces)"
                           % (e.of, e.start, cat.hearts["containers"], cat.hearts["pieces"]), code="out_of_range")
            sav.set(e.life, 4 * hearts)
            if e.now is not None:
                sav.set(e.now, 4 * hearts)
            edit.say("hearts: %d" % hearts)
            edit.record(give="hearts", value=hearts)
        elif low == "rupees":
            entries = cat.cats["rupees"].entries if "rupees" in cat.cats else []
            if not entries:
                raise Fail("this game's flag list has no rupee flag", code="unsupported_save")
            e = entries[0]
            cap = e.size(sav)
            amount = cap if not n else number(n, "rupees")
            if not 0 <= amount <= cap:
                raise Fail("rupees: 0 to %d (what Link's wallet holds%s)" % (cap, "" if cap else ": he has none, give a wallet first (see: items)"), code="out_of_range" if cap else "needs_bag")
            sav.set(e.flag, amount)
            edit.say("rupees: %d" % amount)
            edit.record(give="rupees", value=amount)
        elif re.fullmatch(r".+-keys", low):
            dungeon = low[:-5]
            hit = [e for e in cat.cats.get("small-keys", Category("small-keys")).entries if e.area.lower() == dungeon]
            if not hit:
                raise Fail("no small keys in %r: %s" % (dungeon, ", ".join(e.area for e in cat.cats["small-keys"].entries)), code="out_of_range")
            e, amount = hit[0], number(n, "%s-keys" % hit[0].area) if n else hit[0].of
            if not 0 <= amount <= e.of:
                raise Fail("%s has %d small keys, not %s" % (humanize(e.area), e.of, amount), code="out_of_range")
            sav.set(e.found, max(sav.get(e.found) or 0, amount))
            sav.set(e.held, amount)
            edit.say("%s: %d small keys in hand" % (humanize(e.area), amount))
            edit.record(give="%s-keys" % e.area, value=amount)
        else:
            item = cat.find(key)
            if n:
                amount = number(n, item.label)
                item.set_amount(sav, amount)
                edit.say("%s: %d" % (item.label, amount))
                edit.record(give=item.ident, value=amount)
            else:
                item.put(sav, True)
                if item.counted and item.cap(sav):
                    sav.set(item.stock, item.cap(sav))
                edit.say("%s: given%s" % (item.label, "" if not item.counted else " (%s)" % item.describe(sav)))
                edit.record(give=item.ident, value=sav.get(item.stock) if item.counted else None)


# ------------------------------------------------------------------------------------------------------ start places
def starts(game):
    return game.files.byml("Banc/BancBasedResource/StartPos.byml.zs")


def age_of(banc):
    return "adult" if "_Adult" in banc else "child" if banc.endswith("_Child") else None


def pick_banc(game, area, age):
    table = starts(game)
    if area in table:
        return area
    if age and "%s_%s" % (area, age.capitalize()) in table:
        return "%s_%s" % (area, age.capitalize())
    options = [b for b in table if b.startswith(area + "_") and age_of(b)]
    if options:
        raise Fail("%s is one of %s: give --age or the full name" % (area, ", ".join(options)), code="needs_age")
    raise Fail("no area %r (see: places)" % area, code="unknown_place")


def resolve_start(game, spec, age):
    table = starts(game)
    if "/" in spec:
        area, _, name = spec.partition("/")
        name = "" if name == "(default)" else name
        banc = pick_banc(game, area, age)
        if name not in table[banc]:
            raise Fail("%s has no start %r: %s" % (banc, name, " ".join(n or "(default)" for n in sorted(table[banc]))), code="unknown_place")
    else:
        found = [b for b, p in table.items() if spec in p and (not age or age_of(b) in (None, age))]
        if len(found) != 1:
            raise Fail("start %r is in %s: write AREA/%s" % (spec, ", ".join(found) or "no area", spec), code="unknown_place")
        banc, name = found[0], spec
    p = table[banc][name]
    rot = p["Rot"]
    yaw = rot[1] if abs(rot[0]) < 1.6 else math.pi - rot[1]
    return banc, tuple(p["Trans"]), yaw, name


def bancparam(game, banc):
    rel = "Banc/GameBancParam/%s.game__banc__GameBancParam.bgyml" % banc
    return game.files.byml(rel) if game.files.exists(rel) else None


def do_start(game, slot, edit, spec, age):
    cat = game.catalogue
    sav = slot.progress
    banc, pos, yaw, place = resolve_start(game, spec, age)
    if banc not in game.placements.folder:
        raise Fail("%s has a start list but no placement files in this game folder: it cannot be loaded" % banc, code="not_loadable")
    param = bancparam(game, banc)
    if param is None:
        raise Fail("%s has no Banc/GameBancParam entry: the game has no area of that name" % banc, code="not_loadable")
    lo, hi = param.get("WorldAabbMin"), param.get("WorldAabbMax")
    if lo and hi:
        for i, ax in enumerate("XYZ"):
            if not lo[ax] <= pos[i] <= hi[ax]:
                raise Fail("%s = %.1f is outside %s (%s to %s)" % (ax.lower(), pos[i], banc, lo[ax], hi[ax]), code="out_of_range")
    forced = age_of(banc) or ("adult" if param.get("IsChildWhenChangeBanc") is False else "child")
    chosen = age or forced
    if chosen != forced:
        if age_of(banc):
            raise Fail("%s is for %s Link, not %s" % (banc, forced, chosen), code="wrong_age")
        edit.say("note: the game makes Link %s when he enters %s" % (forced, banc))
    st = cat.flags
    missing = [n for n in ("Sequence_CurrentBanc", "System_CurrentBancIndex", "PlayerStatus.SavePos", "PlayerStatus.SavePosRadY",
                           "Player_Pos_For_Map", "Player_Rot_For_Map", "Sequence_IsChildhood") if st[n] is None or not sav.has(st[n])]
    if missing:
        raise Fail("this save has no %s: it is not a save this tool knows how to move" % ", ".join(missing), code="unsupported_save")
    sav.set(st["Sequence_CurrentBanc"], banc)
    sav.set(st["System_CurrentBancIndex"], param["AreaIndex"])
    sav.set(st["PlayerStatus.SavePos"], pos)
    sav.set(st["PlayerStatus.SavePosRadY"], yaw)
    sav.set(st["Player_Pos_For_Map"], pos)
    sav.set(st["Player_Rot_For_Map"], math.degrees(yaw) - 180.0)
    for h, v in ((0x4A6BDB7D, banc), (0x8773F02D, pos)):   # (second copies of the area and the place, kept by the world manager)
        if sav.has(h):
            sav.set(h, v)
    sav.set(st["Sequence_IsChildhood"], chosen == "child")
    cap = slot.caption
    if cap is not None:
        location = (param.get("BaseLocation") or "").rsplit("/", 1)[-1].split(".")[0]
        for name, v in (("CaptionData.LocationName", location), ("CaptionData.Pos", pos)):
            if cap.has(murmur3(name)):
                cap.set(murmur3(name), v)
        if cap.has(0x0CCCC6CD):    # (the picture's map, as "<folder>/<map>")
            cap.set(0x0CCCC6CD, "%s/%s" % (game.placements.folder[banc], banc))
    edit.say("start: %s Link in %s at %s" % (chosen, banc, ", ".join("%.1f" % v for v in pos)))
    edit.record(start="%s/%s" % (banc, place or "(default)"), area=banc, position=[round(v, 3) for v in pos], age=chosen)


# ---------------------------------------------------------------------------------------------------- writing it out
def backup(folder, backup_dir, label):
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    dest = os.path.join(backup_dir, "edit-%s-%s" % (label, stamp))
    n = 1
    while os.path.exists(dest):
        n += 1
        dest = os.path.join(backup_dir, "edit-%s-%s-%d" % (label, stamp, n))
    os.makedirs(backup_dir, exist_ok=True)
    shutil.copytree(folder, dest, symlinks=True)
    return dest


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def current(path):
    """What a file holds now, or None when there is no such file."""
    try:
        return read_bytes(path)
    except FileNotFoundError:
        return None


def guard(args, folder):
    """The refusals that need no file: a game that runs (it writes its save again on exit and undoes the edit) and NX2navi's
    save still waiting. A command asks before it reads a slot, and again before it writes."""
    if args.dry_run or args.force:
        return
    running = saves.running_games()
    if running:
        refusal = Fail("close %s first: a running game writes its save again on exit and undoes the edit (--force to go on)"
                       % " and ".join(running), code="running")
        refusal.extra["games"] = running
        raise refusal
    if saves.pending_commit(folder):
        raise Fail("NX2navi still has a save waiting in %s: start and quit it first (--force to go on)" % saves.pending_commit(folder), code="nx2navi_pending")


def unchanged(folder, expected):
    """Refuses when a file is not what the command read (a game saved, or another program wrote, while it worked): the edit
    was made from the old bytes, and writing it would undo the newer save. Not tied to --force: that says the process check
    is wrong, not that a file did not change."""
    moved = [p for p, data in expected.items() if current(p) != data]
    if moved:
        names = relative(folder, moved)
        refusal = Fail("%s changed since this command read it: nothing was written, run it again" % " and ".join(names), code="changed_meanwhile")
        refusal.extra["files"] = names
        raise refusal


def put_back(path, original):
    """Puts one file back as `original` was (None: no file, so it is removed again). True only when the disk then holds exactly
    that: a restore is read back and never assumed, and one that raised can still have left the file as it was."""
    try:
        if original is None:
            if os.path.exists(path):
                os.unlink(path)
            if not os.listdir(os.path.dirname(path)):     # (the folder of a slot that was new)
                os.rmdir(os.path.dirname(path))
        else:
            osf.write_atomic(path, original)
    except OSError:
        pass
    try:
        return current(path) == original
    except OSError:
        return False


def commit(args, folder, game, files, expected):
    """Write {path: bytes}: backup, atomic writes, read back; restore on any failure. files in the order to write. expected is
    {path: the bytes the command read there, None for no file} for every file the edit was made from or replaces: the writes
    go ahead only while the disk still holds exactly that, and it is what a failed write puts back."""
    if args.dry_run:
        if not args.json:
            print("Dry run: nothing was changed")
        return None
    guard(args, folder)
    from_saves("link", saves.refuse_links, folder)       # (the backup and the writes would follow a link into some other folder)
    backup_dir = args.backup_dir or saves.default_backup_dir()
    try:
        inside = os.path.commonpath([os.path.realpath(backup_dir), os.path.realpath(folder)]) == os.path.realpath(folder)
    except ValueError:      # (another drive: Windows)
        inside = False
    if inside:
        raise Fail("choose a --backup-dir outside the save folder (%s)" % folder, code="backup_inside_save")
    unchanged(folder, expected)      # (before the backup: a refused command leaves none behind)
    where = backup(folder, backup_dir, os.path.basename(os.path.normpath(folder))[:16] or "save")
    unchanged(folder, expected)      # (the backup takes time: a game that saved meanwhile shows here)
    written = []
    try:
        for path, data in files.items():
            os.makedirs(os.path.dirname(path), exist_ok=True)
            written.append(path)
            osf.write_atomic(path, data)
            if read_bytes(path) != data:
                raise Fail("%s reads back different from what was written" % path, code="write_failed")
            osf.SaveFile(data, game.data, path)     # (it still parses)
    except BaseException as failure:
        left = [p for p in written if not put_back(p, expected[p])]
        if left:
            names = relative(folder, left)
            lost = Fail("the edit failed (%s) and these files could NOT be put back: %s; copy them from the backup %s"
                        % (str(failure) or type(failure).__name__, " and ".join(names), where), code="restore_failed")
            lost.extra.update(not_restored=names, backup=where)
            raise lost from failure
        failure.extra = dict(getattr(failure, "extra", {}), backup=where)
        if not args.json:
            print("The edit failed; the files were put back (the backup is %s)" % where, file=sys.stderr)
        raise
    if not args.json:
        print("Backup of the save: %s" % where)
    return where


def from_saves(code, call, *args):
    """A call into longshot_saves.py: what it refuses with comes out as ours, with the reason code the caller names."""
    try:
        return call(*args)
    except saves.Fail as e:
        raise Fail(str(e), code=code) from None


def open_save(args):
    """(save folder, its profile id) from --save, --longshot and --profile."""
    if args.save:
        found = from_saves("no_save", saves.locate, saves.FOLDER, args.save, "--save")[1]
        profile, folder = from_saves("pick_profile", saves.pick, found, "the folder", "--profile <id>", args.profile)
    else:
        found = from_saves("no_save", saves.locate, saves.LONGSHOT, args.longshot, "--longshot")[1]
        profile, folder = from_saves("pick_profile", saves.pick, found, "Longshot", "--longshot <the user id folder>", args.profile)
    return folder, profile


def need_game(args):
    path = args.game or os.environ.get("LONGSHOT_GAME") or (os.getcwd() if os.path.isdir(os.path.join(os.getcwd(), "romfs")) else None)
    if not path:
        raise Fail("--game is needed: your game folder (the one with its romfs folder), or LONGSHOT_GAME", code="no_game")
    return Game(path, args.language)


def load_slot(folder, game, number, need_caption=False):
    slot = Slot(folder, number, game)
    if slot.progress is None:
        raise Fail("%s has no slot_%02d (slots: %s)" % (folder, number, ", ".join("%02d" % n for n in slot_numbers(folder)) or "none"), code="no_slot")
    problem = slot.progress.revision_problem()
    if problem:
        raise Fail(problem + ": edit it with the game version that wrote it", code="other_version")
    return slot


# --------------------------------------------------------------------------------------------------------------- run
def cmd_report(args, game, folder):
    numbers = [parse_slot(args.slot)] if args.slot else slot_numbers(folder)
    if not numbers:
        raise Fail("%s has no slot" % folder, code="no_slot")
    cat = game.catalogue
    reports = []
    for n in numbers:
        try:
            slot = Slot(folder, n, game)
            if slot.progress is None:
                raise Fail("no slot_%02d in %s" % (n, folder), code="no_slot")
            reports.append(evaluate(game, cat, slot))
        except Fail as e:
            if args.slot:
                raise
            reports.append({"slot": "slot_%02d" % n, "unreadable": str(e)})     # (one damaged slot does not hide the others)
    if args.json:
        print(json.dumps({"schema": SCHEMA, "command": "report", "ok": True, "save": folder, "game_revision": game.data.revision,
                          "slots": reports}, indent=2))
    else:
        print("Save: %s" % folder)
        print("\n\n".join(render(r, args.missing) for r in reports))
    return 0


def cmd_edit(args, game, folder, on):
    guard(args, folder)
    slot = load_slot(folder, game, parse_slot(args.slot))
    edit = Edit(folder, game)
    before = slot.progress.to_bytes()
    do_targets(game, slot, edit, args.targets, on)
    return finish(args, game, folder, slot, edit, before)


def cmd_give(args, game, folder):
    guard(args, folder)
    slot = load_slot(folder, game, parse_slot(args.slot))
    edit = Edit(folder, game)
    before = slot.progress.to_bytes()
    do_give(game, slot, edit, args.items)
    return finish(args, game, folder, slot, edit, before)


def cmd_start(args, game, folder):
    guard(args, folder)
    slot = load_slot(folder, game, parse_slot(args.slot))
    edit = Edit(folder, game)
    before = slot.progress.to_bytes()
    do_start(game, slot, edit, args.place, args.age)
    return finish(args, game, folder, slot, edit, before)


def relative(folder, paths):
    return [os.path.relpath(p, folder).replace(os.sep, "/") for p in paths]


def show(args, doc):
    """The command's JSON object, one to a command."""
    print(json.dumps(dict({"schema": SCHEMA, "command": args.command, "ok": True}, **doc), indent=2))


def finish(args, game, folder, slot, edit, before):
    if not args.json:
        for line in edit.said:
            print(line)
    sync_caption(game.catalogue, slot)
    files = collections.OrderedDict()
    now = slot.progress.to_bytes()
    if now != before:
        files[os.path.join(slot.dir, "progress.sav")] = now
    if slot.caption is not None and slot.caption.to_bytes() != slot.caption.original:
        files[os.path.join(slot.dir, "caption.sav")] = slot.caption.to_bytes()
    doc = {"slot": slot.name, "dry_run": bool(args.dry_run), "changed": bool(files), "said": edit.said, "changes": edit.changes,
           "files": relative(folder, files), "backup": None, "read_back": None}
    if not files:
        if not args.json:
            print("Nothing to change: the slot already is that way")
        else:
            show(args, doc)
        return 0
    doc["backup"] = commit(args, folder, game, files, slot.snapshot())
    if not args.dry_run:
        after = evaluate(game, game.catalogue, Slot(folder, slot.number, game))
        doc["read_back"] = {"complete": after["complete"], "missing_total": after["missing_total"]}
        if not args.json:
            print("Read back: %s" % ("100%" if after["complete"] else "%d missing" % after["missing_total"]))
    if args.json:
        show(args, doc)
    return 0


def cmd_copy(args, game, folder):
    src, dst = parse_slot(args.src), parse_slot(args.dst)
    if src == dst:
        raise Fail("that is the same slot", code="same_slot")
    guard(args, folder)
    source = load_slot(folder, game, src)
    target = os.path.join(folder, "slot_%02d" % dst)
    held = {os.path.join(target, name): current(os.path.join(target, name)) for name in ("caption.sav", "progress.sav")}
    if held[os.path.join(target, "progress.sav")] is not None and not args.overwrite:
        raise Fail("slot_%02d already holds a save: --overwrite replaces it (the backup keeps it)" % dst, code="would_overwrite")
    files = collections.OrderedDict()   # (the caption first: a slot exists once its progress.sav does)
    for name, sav in (("caption.sav", source.caption), ("progress.sav", source.progress)):
        if sav is not None:
            files[os.path.join(target, name)] = sav.original
    said = "copy slot_%02d -> slot_%02d (%s)" % (src, dst, ", ".join(os.path.basename(p) for p in files))
    if not args.json:
        print(said)
    where = commit(args, folder, game, files, {**source.snapshot(), **held})     # (the writes go ahead while source and destination still are as read)
    if args.json:
        show(args, {"slot": "slot_%02d" % dst, "from": "slot_%02d" % src, "to": "slot_%02d" % dst, "dry_run": bool(args.dry_run),
                    "changed": True, "said": [said], "changes": [{"copy": "slot_%02d" % src, "to": "slot_%02d" % dst}],
                    "files": relative(folder, files), "backup": where, "read_back": None})
    return 0


def cmd_targets(args, game):
    cat = game.catalogue
    print("TARGETs for set and clear: all; a category; CATEGORY/AREA; one entry (an id below); flag:NAME[=VALUE]\n")
    for c in cat.cats.values():
        print("%s (%d)" % (c.id, len(c.entries)))
        for area, entries in c.areas().items():
            if area:
                print("    %s/%s  (%d)" % (c.id, area, len(entries)))
            elif len(c.entries) <= 6 or args.all:
                for e in entries:
                    print("    %s" % e.id)
    return 0


def cmd_items(args, game):
    cat = game.catalogue
    if args.json:
        items = [{"id": e.ident, "label": e.label, "category": c.id, "counted": e.counted}
                 for c in cat.cats.values() for e in c.entries if isinstance(e, Item)]
        hearts = cat.cats["hearts"].entries[0].of if "hearts" in cat.cats else None
        show(args, {"items": items, "gives": [g for g, c in (("hearts", "hearts"), ("rupees", "rupees")) if c in cat.cats],
                    "small_keys": [{"dungeon": e.area, "of": e.of} for e in cat.cats.get("small-keys", Category("small-keys")).entries],
                    "hearts": None if hearts is None else {"min": 1, "max": hearts}})
        return 0
    for c in cat.cats.values():
        if isinstance(c.entries[0], Item):
            print("%s:" % c.title)
            for e in c.entries:
                print("    %-34s %s%s" % (e.ident, e.label, "" if not e.counted else "   (counted: give %s=N)" % e.ident))
    print("\ngive also takes hearts=N, rupees=N and DUNGEON-keys=N (see: targets, small-keys)")
    return 0


def cmd_places(args, game):
    rows = []
    for banc, names in starts(game).items():
        if args.filter and args.filter.lower() not in banc.lower():
            continue
        if args.json:
            for n in sorted(names):
                rows.append({"area": banc, "name": n or "(default)", "default": not n, "spec": "%s/%s" % (banc, n or "(default)"),
                             "age": age_of(banc), "loadable": banc in game.placements.folder})
            continue
        loadable = "" if banc in game.placements.folder else "   (cannot be loaded: no placement files)"
        print("%s: %s%s" % (banc, " ".join(sorted(n or "(default)" for n in names)), loadable))
    if args.json:
        show(args, {"places": rows})
    return 0


def build_parser():
    # (the options every command takes, before or after its name: the ones after override only when given)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--game", metavar="DIR", default=argparse.SUPPRESS,
                        help="your game folder (with romfs), or the RomFS folder; or LONGSHOT_GAME")
    common.add_argument("--language", metavar="PREFIX", default=argparse.SUPPRESS,
                        help="the game's text language for names (default %s)" % DEFAULT_LANGUAGE)
    common.add_argument("--longshot", metavar="DIR", default=argparse.SUPPRESS,
                        help="Longshot's data folder (Windows: the game folder)")
    common.add_argument("--save", metavar="DIR", default=argparse.SUPPRESS, help="edit this save folder instead of Longshot's")
    common.add_argument("--profile", metavar="ID", default=argparse.SUPPRESS, help="the profile, when several have saves")
    common.add_argument("--backup-dir", metavar="DIR", default=argparse.SUPPRESS,
                        help="where the backup goes (default: the one longshot_saves.py uses)")
    common.add_argument("--dry-run", action="store_true", default=argparse.SUPPRESS,
                        help="say what would change and write nothing")
    common.add_argument("--force", action="store_true", default=argparse.SUPPRESS, help="edit even if a game seems to be running")
    common.add_argument("--json", action="store_true", default=argparse.SUPPRESS,
                        help="print one JSON object (a schema version, what changed, the backup, or the reason a command refused)")
    p = argparse.ArgumentParser(prog="longshot_save_editor.py", description=__doc__.split("\n\n")[0], parents=[common])
    sub = p.add_subparsers(dest="command", required=True)
    r = sub.add_parser("report", help="what each slot has and is missing", parents=[common])
    r.add_argument("slot", nargs="?")
    r.add_argument("--missing", action="store_true", help="only the categories that are not complete")
    for name, help_ in (("set", "make targets done, owned or found"), ("clear", "take targets away")):
        s = sub.add_parser(name, help=help_, parents=[common])
        s.add_argument("slot")
        s.add_argument("targets", nargs="+", metavar="TARGET")
    s = sub.add_parser("give", help="items, hearts=N, rupees=N, DUNGEON-keys=N", parents=[common])
    s.add_argument("slot")
    s.add_argument("items", nargs="+", metavar="ITEM[=N]")
    s = sub.add_parser("start", help="where Link starts: AREA/NAME from `places`", parents=[common])
    s.add_argument("slot")
    s.add_argument("place")
    s.add_argument("--age", choices=PICTURE_AGES)
    s = sub.add_parser("copy", help="copy one slot to another", parents=[common])
    s.add_argument("src")
    s.add_argument("dst")
    s.add_argument("--overwrite", action="store_true", help="replace a slot that holds a save")
    s = sub.add_parser("targets", help="what set and clear take", parents=[common])
    s.add_argument("--all", action="store_true")
    sub.add_parser("items", help="the items give takes", parents=[common])
    s = sub.add_parser("places", help="the named start places", parents=[common])
    s.add_argument("filter", nargs="?")
    return p


def main(argv=None):
    for stream in (sys.stdout, sys.stderr):      # (the game's text has typographic quotes: a Windows console says "?" for them)
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")
    # (the options common to every command have no default of their own, so that one given before the command's name survives)
    defaults = argparse.Namespace(game=None, language=None, longshot=None, save=None, profile=None, backup_dir=None,
                                  dry_run=False, force=False, json=False)
    args = build_parser().parse_args(sys.argv[1:] if argv is None else list(argv), defaults)
    try:
        game = need_game(args)
        if args.command in ("targets", "items", "places"):
            return {"targets": cmd_targets, "items": cmd_items, "places": cmd_places}[args.command](args, game)
        folder, _ = open_save(args)
        if args.command == "report":
            return cmd_report(args, game, folder)
        if args.command in ("set", "clear"):
            return cmd_edit(args, game, folder, args.command == "set")
        return {"give": cmd_give, "start": cmd_start, "copy": cmd_copy}[args.command](args, game, folder)
    except (Fail, saves.Fail) as e:
        return refuse(args, e)
    except OSError as e:
        if not args.json:
            raise
        return refuse(args, e, "io_error")


def refuse(args, e, code=None):
    """A command that did not do what it was asked: the reason on stderr, or as the --json object on stdout."""
    if not args.json:
        print("error: %s" % e, file=sys.stderr)
        return 1
    error = {"code": code or getattr(e, "code", "error"), "message": str(e)}
    error.update(getattr(e, "extra", {}))
    print(json.dumps({"schema": SCHEMA, "command": args.command, "ok": False, "error": error}, indent=2))
    return 1


if __name__ == "__main__":
    sys.exit(main())
