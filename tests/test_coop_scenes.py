"""host/coop_scenes.c without a game: the list of "this scene was played" flags a game makes on its own PC from its own files.

Co-op's progress sync shares a saved flag a player's game sets. The game sets one for every event it plays (HavePlayedEvent.<event>:
a cutscene, a talk), so a scene one player watched would be skipped by every other player the moment the flag arrived. The room's
rule "Story scenes" (docs/coop.md) keeps those flags each player's own, except the ones other data of the game names (a flow, a map
placement, an AI schedule, a logic graph, an actor pack reads it: it opens a way). No list of the game's flags is in the source:
host/coop_scenes.c makes it at run time from the player's RomFS; every name in this test is made up.

This driver writes a made-up RomFS as a container, with its own MurmurHash3 and its own spec of what it wrote (the expected list,
hash for hash), and runs tests/coop_scenes_test.c over it (the module with ASan and UBSan, its callbacks over the container):

- the hash the game names its flags by, against published vectors;
- every event of the table (a BYML of either byte order, one flag per row) is listed as a scene unless a token HavePlayedEvent.<name>
  with that whole name is in a file of the folders the scan reads (event flows, maps, logic graphs, AI schedules, actor packs, the
  table itself, in plain files and in zstd ones; a file of the folders it skips gates nothing); a longer token, a lower case one,
  another separator or a name past the bound is no gate; an undecodable or unreadable file is counted and the scan goes on;
- the same list and stamp whatever order the folders are listed in; the cache's key follows the sizes of the files read;
- the cache file: round trip, another key, damage anywhere, a short or long file, an empty list: refused;
- a tree that cannot be listed, a missing or undecodable table, a file over the read cap, and hostile tables (cut short, offsets
  and counts out of range, other value kinds, a long name) refused or read as far as they are sound, never crashed on;
- the second list, the "seen it" markers (a hint Navi gave, a tutorial the action guide showed, a first talk): the hashes of the structs' names are given
  to the module, and every "<kind>.<member>" a scanned file holds, the kind a whole token and the member a whole name, is named (a member something else
  reads), whatever comes before the kind; another struct, a lower case kind, other letters before the dot, another separator, a member past the bound, a folder
  the scan skips, an unreadable or undecodable file name nothing; the list is sorted, whatever order the folders come in; it is part of the cache and of its key;
- a kind with own_flow (the markers an event flow sets and asks by their full name): a member that exactly one flow file names, once or twice, and no other readable file of the folders
  scanned names, is the flow's own and is not in the list (counted apart); a member two flow files name (a flow's variant too), or a flow and any other file, or a file that is no flow, is;
  a skipped folder, an unreadable or undecodable file does not count; a kind without own_flow names it whatever file holds it; `--mutations` breaks the module in ten places, each must fail;
- the source holds no list of the game's flags.

    python -I -B tests/test_coop_scenes.py [--cc gcc] [--mutations]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
TABLE = "RSDB/EventSetting.Product.999.rstbl.byml.zs"
PREFIX = "HavePlayedEvent."
LONG255 = "L" + "x" * 254
LONG256 = "M" + "y" * 255
KINDS = ("Zz_Talked", "Zz_Hint", "Zz_Own")   # made-up struct names of "seen it" markers: the module is given their hashes and lengths only
OWN_FLOW = ("Zz_Own",)                        # the kinds whose members the one event flow that names them reads for itself (CoopSceneKind.own_flow)
FLOW = "Event/EventFlow/"


def murmur3(data, seed=0):
    """MurmurHash3 x86 32, written again here: nothing is shared with host/coop_scenes.c"""
    data = data.encode() if isinstance(data, str) else data
    c1, c2, h = 0xcc9e2d51, 0x1b873593, seed
    rounded = len(data) & ~3
    for i in range(0, rounded, 4):
        k = int.from_bytes(data[i:i + 4], "little")
        k = (k * c1) & 0xffffffff
        k = ((k << 15) | (k >> 17)) & 0xffffffff
        k = (k * c2) & 0xffffffff
        h ^= k
        h = ((h << 13) | (h >> 19)) & 0xffffffff
        h = (h * 5 + 0xe6546b64) & 0xffffffff
    k = 0
    for i, b in enumerate(data[rounded:]):
        k |= b << (8 * i)
    if len(data) & 3:
        k = (k * c1) & 0xffffffff
        k = ((k << 15) | (k >> 17)) & 0xffffffff
        k = (k * c2) & 0xffffffff
        h ^= k
    h ^= len(data)
    h ^= h >> 16
    h = (h * 0x85ebca6b) & 0xffffffff
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & 0xffffffff
    return h ^ (h >> 16)


# ---------------------------------------------------------------- a BYML of either byte order
def head(kind, count, order):
    return struct.pack("<I", kind | count << 8) if order == "<" else struct.pack(">I", kind << 24 | count)


def string_table(strings, order):
    """a string table node: type 0xc2, count, offsets (count + 1), the strings, padded"""
    n = len(strings)
    at = 4 + 4 * (n + 1)
    offsets, body = [], b""
    for s in strings:
        offsets.append(at + len(body))
        body += s.encode() + b"\0"
    offsets.append(at + len(body))
    node = head(0xc2, n, order) + b"".join(struct.pack(order + "I", o) for o in offsets) + body
    return node + b"\0" * (-len(node) % 4)


def byml(rows, order="<"):
    """a root array of dicts; a row is {key: str | int}; the key and string tables are sorted as the game's are"""
    keys = sorted({k for r in rows for k in r})
    strings = sorted({v for r in rows for v in r.values() if isinstance(v, str)})
    key_node, str_node = string_table(keys, order), string_table(strings, order)
    key_at, str_at = 16, 16 + len(key_node)
    arr_at = str_at + len(str_node)
    n = len(rows)
    dicts, offsets, at = [], [], arr_at + 4 + n + (-n % 4) + 4 * n
    for r in rows:
        node = head(0xc1, len(r), order)
        for k in sorted(r, key=keys.index):
            v = r[k]
            kind, word = (0xa0, strings.index(v)) if isinstance(v, str) else (0xd1, v & 0xffffffff)
            node += (struct.pack("<I", keys.index(k) | kind << 24) if order == "<" else struct.pack(">I", keys.index(k) << 8 | kind))
            node += struct.pack(order + "I", word)
        offsets.append(at)
        dicts.append(node)
        at += len(node)
    array = head(0xc0, n, order) + bytes([0xc1] * n) + b"\0" * (-n % 4) + b"".join(struct.pack(order + "I", o) for o in offsets)
    magic = b"YB" if order == "<" else b"BY"
    return magic + struct.pack(order + "HIII", 7, key_at, str_at, arr_at) + key_node + str_node + array + b"".join(dicts)


def zs(data):
    """the made-up zstd frame: a marker the fixture's decoder strips and the bytes obscured, so that a scan of the undecoded bytes finds nothing"""
    return b"ZS1\0" + bytes(b ^ 0x5a for b in data)


def naming(*names, noise=b""):
    """a blob that names flags: junk, then each name after the prefix, ended by a different byte each time"""
    enders = [b"\0", b'"', b" ", b".", b"\n", b"\xff"]
    out = bytearray(noise)
    for i, name in enumerate(names):
        out += b"\x01\x02junk" + PREFIX.encode() + name.encode() + enders[i % len(enders)]
    return bytes(out)


# ---------------------------------------------------------------- the made-up game
EVENTS = ["Dm_Own_0000", "Dm_Own_0010", "1234567_89_0_C1_N", "Dm_GateFlow_0000", "Dm_GateBanc_0000", "Dm_GateLogic_0000", "Dm_GatePack_0000",
          "Dm_GateAi_0000", "Dm_GateEvent_0000", "Dm_GatePlain_0000", "Dm_GateEnd_0000", "Dm_GateNul_0000", "Dm_Prefix_0010",
          "Dm_Prefix_0010_Extra", "Dm_Case_0000", "Dm_Unscanned_0000", "Dm_InBad_0000", "Dm_Table_0000", LONG255, LONG256]
# the folders the module scans (it names them; this list is the test's own copy: a folder dropped or added there changes a result)
SCANNED = ("AI", "AISchedule", "ActorSystem", "AoC1", "BSA", "Banc", "Chemical", "Component", "Env", "Event/EventFlow", "Event/ResidentEventList",
           "Game", "GameData", "GameParameter", "Layout2Shader", "Lib", "Life", "Logic", "Pack", "Perception", "RSDB", "Reaction", "Scene",
           "Sequence", "System", "VolumeStats", "WorldMgr")
# path, how it is stored, the flags it names, and whether the host can read it (how 1: it cannot)
FILES = [
    ("Event/EventFlow/Flow.bfevfl.zs", "zs", ["Dm_GateFlow_0000"]),
    ("Banc/Area/Static.bcett.byml.zs", "zs", ["Dm_GateBanc_0000", "Dm_NotAnEvent_0000"]),
    ("Banc/Area/Plain.bin", "plain", ["Dm_GatePlain_0000"]),
    ("Logic/gate.ainb", "plain", ["Dm_GateLogic_0000"]),
    ("Pack/Actor/Npc.pack.zs", "zs", ["Dm_GatePack_0000"]),
    ("Component/AIScheduleParam/Npc.bgyml", "plain", ["Dm_GateAi_0000"]),
    ("Event/ResidentEventList/list.bin", "plain", ["Dm_GateEvent_0000"]),
    ("Game/end.bin", "end", ["Dm_GateEnd_0000"]),             # (the token is the last bytes of the file)
    ("Game/nul.bin", "plain", ["Dm_GateNul_0000", LONG255]),   # (a token of exactly 255 characters gates)
    ("Game/exact.bin", "exact", ["Dm_Prefix_0010_Extra"]),     # (the file is the token and nothing else)
    ("WorldMgr/long.bin", "long", []),                         # (a token of 300 characters: no event has that name)
    ("AoC1/case.bin", "case", []),                             # (lower case, other separators, no name: no gate)
    ("Event/Movie/clip.zs", "zs", ["Dm_Unscanned_0000"]),      # (folders the scan skips)
    ("Sound/ignored.bin", "plain", ["Dm_Unscanned_0000"]),
    ("UI/skipped.zs", "zs", ["Dm_Own_0010"]),
    ("Banc/Area/Bad.bcett.byml.zs", "bad", ["Dm_InBad_0000"]),  # (a frame the reader cannot decode)
    ("Pack/Actor/Locked.pack.zs", "locked", ["Dm_Own_0000"]),   # (a file the host cannot read)
    ("Scene/empty.bin", "empty", []),
]


# files that hold "<kind>.<member>" tokens: path, how it is stored, the flags it names (a kind and a member each, made up), and whether the host can read it
KIND_FILES = [
    ("Event/EventFlow/Kind.bfevfl.zs", "zs", ["Zz_Talked.Npc_Flow", "Zz_Hint.H001"]),
    ("Logic/kind.ainb", "plain", ["Zz_Hint.H002"]),
    ("Banc/Area/Kind.byml", "plain", ["Zz_Talked.Npc_Banc", "Zz_Other.Npc_Other"]),   # (a struct that is no kind of the module's names nothing)
    ("Game/kindend.bin", "end", ["Zz_Talked.Npc_End"]),                              # (the member is the last bytes of the file)
    ("Game/kindbound.bin", "bound", ["Zz_Talked." + LONG255]),                       # (a member of exactly 255 characters names; one of 256 does not)
    ("Game/kindcase.bin", "kindcase", ["Zz_Hint.H_Dot", "Zz_Talked.Npc_Long"]),      # (after a run of tokens that are no name: these are, the second after other letters)
    ("Sound/kindignored.bin", "plain", ["Zz_Talked.Npc_Unscanned"]),                 # (a folder the scan skips)
    ("Banc/Area/KindBad.bcett.byml.zs", "bad", ["Zz_Hint.H_InBad"]),                 # (a frame the reader cannot decode)
    ("Pack/Actor/KindLocked.pack.zs", "locked", ["Zz_Hint.H_Locked"]),               # (a file the host cannot read)
    # a kind whose members the one flow that names them reads for itself (own_flow): a member named by a single event flow file and nothing else is not named
    ("Event/EventFlow/OwnA.bfevfl.zs", "zs", ["Zz_Own.Only_A", "Zz_Own.Twice", "Zz_Own.Twice"]),           # (one flow, a name twice in it: still one)
    ("Event/EventFlow/OwnB.bfevfl.zs", "zs", ["Zz_Own.Two_Flows", "Zz_Own.Flow_And_Logic", "Zz_Own.Flow_And_Sound"]),
    ("Event/EventFlow/OwnC.110.bfevfl.zs", "zs",    ["Zz_Own.Two_Flows"]),                                 # (a second flow file, even a variant of the first: another reader)
    ("Logic/own.ainb", "plain", ["Zz_Own.Flow_And_Logic", "Zz_Own.Only_Logic"]),                           # (a file that is no flow: something else reads it)
    ("Banc/Area/OwnBanc.byml", "plain", ["Zz_Own.Only_Banc"]),
    ("Sound/ownignored.bin", "plain", ["Zz_Own.Flow_And_Sound"]),                                          # (a folder the scan skips names nothing)
    ("Event/EventFlow/OwnLocked.bfevfl.zs", "locked", ["Zz_Own.Flow_And_Locked"]),                         # (nor a file the host cannot read)
    ("Event/EventFlow/OwnD.bfevfl.zs", "zs", ["Zz_Own.Flow_And_Locked"]),
    ("Event/EventFlow/OwnBad.bfevfl.zs", "bad", ["Zz_Own.Flow_And_Bad"]),
    ("Event/EventFlow/OwnE.bfevfl.zs", "zs",    ["Zz_Own.Flow_And_Bad", "Zz_Talked.Npc_Own_Flow"]),        # (a kind without own_flow named by a flow is named all the same)
]
# the same tokens that are no name of a kind's member
KIND_CASE_NOISE = ("zz_talked.Npc_Case ZZ_TALKED.Npc_Case Zz_Talkeds.Npc_S Zz_Talked. Zz_Talked: Npc_Colon Zz_Talked_Npc_Under "
                   ".Zz_Talked Zz_Talked.\0 Zz_Hint.-Npc_Dash Zz_Talked." + LONG256 + " ")


def scanned(path):
    return any(path == r or path.startswith(r + "/") for r in SCANNED)


def render(how, names):
    """the bytes of a file and its how"""
    if how == "empty":
        return b"", 0
    if how == "exact":
        return (PREFIX + names[0]).encode(), 0
    if how == "end":
        return b"noise" + PREFIX.encode() + names[0].encode(), 0
    if how == "long":
        return PREFIX.encode() + b"Dm_TooLong_0000" + b"z" * 300 + b"\0", 0
    if how == "case":
        return b"haveplayedevent.Dm_Case_0000 HAVEPLAYEDEVENT.Dm_Case_0000 HavePlayedEvents.Dm_Case_0000 HavePlayedEvent_Dm_Case_0000 HavePlayedEvent.", 0
    if how == "bad":
        return b"ZSX\0" + naming(*names), 0
    if how == "locked":
        return naming(*names), 1
    blob = naming(*names, noise=bytes(range(1, 40)))
    return (zs(blob) if how == "zs" else blob), 0


def render_kind(how, names):
    """the bytes of a file that holds kind tokens and whether the host cannot read it"""
    ends = [b"\0", b'"', b" ", b"\n", b"\xff"]
    blob = bytearray(bytes(range(1, 40)))
    for i, name in enumerate(names):
        blob += b"\x01\x02junk" + name.encode() + ends[i % len(ends)]
    if how == "end":
        blob = bytearray(b"noise" + names[0].encode())
    if how == "bound":
        blob = bytearray(b"\x01" + names[0].encode() + b"\0")
    if how == "kindcase":
        blob = bytearray(KIND_CASE_NOISE.encode() + b"Foo." + names[0].encode() + b" Xjunk" + names[1].encode() + b"\0")
    if how == "bad":
        return b"ZSX\0" + bytes(blob), 0
    if how == "locked":
        return bytes(blob), 1
    return (zs(bytes(blob)) if how == "zs" else bytes(blob)), 0


def table_rows(events):
    """one row per event; the first also holds a token in a string value: the table is a scanned file too (the game's own names two flags so)"""
    rows = [{"__RowId": e, "Other": 1} for e in events]
    rows[0]["Cond"] = PREFIX + "Dm_Table_0000"
    return rows


def container(files):
    out = struct.pack("<I", len(files))
    for path, data, how in files:
        out += struct.pack("<H", len(path)) + path.encode() + struct.pack("<BI", how, len(data)) + data
    return out


def build():
    files = [(TABLE, zs(byml(table_rows(EVENTS))), 0)]
    for path, how, names in FILES:
        data, readable = render(how, names)
        files.append((path, data, readable))
    for path, how, names in KIND_FILES:
        data, readable = render_kind(how, names)
        files.append((path, data, readable))
    return files


def expectations():
    """what the module must say, from this file's own spec: the events, the names each scanned readable file holds"""
    gated = {"Dm_Table_0000"}
    files = 1   # (the table is a file of the scanned RSDB folder)
    skipped = 0
    for path, how, names in FILES:
        if not scanned(path):
            continue
        if how in ("bad", "locked"):
            skipped += 1
            continue
        files += 1
        if how not in ("long", "case", "empty"):
            gated |= set(names)
    events = [e for e in EVENTS if len(e) <= 255]
    scenes = sorted(murmur3(PREFIX + e) for e in events if e not in gated)
    named, seen, own = set(), {}, 0
    for path, how, names in KIND_FILES:
        if not scanned(path):
            continue
        if how in ("bad", "locked"):
            skipped += 1
            continue
        files += 1
        for n in names:
            kind, member = n.split(".", 1)
            if kind in KINDS and len(member) <= 255:
                seen.setdefault(n, set()).add(path)
    for n, paths in seen.items():   # the spec: a member of a kind with own_flow is named by two files or more, or by a file that is no event flow; any other kind's by one
        named_it = n.split(".", 1)[0] not in OWN_FLOW or len(paths) >= 2 or any(not p.startswith(FLOW) for p in paths)
        if named_it:
            named.add(murmur3(n))
        else:
            own += 1
    named = sorted(named)
    numbers = {"events": len(events), "gated": len([e for e in events if e in gated]), "scenes": len(scenes), "files": files, "skipped": skipped, "nnamed": len(named), "own": own}
    return numbers, scenes, named


def hostile(directory):
    """tables the module must refuse (0) or read as far as they are sound (the number of events it must find), one file each"""
    good = byml([{"__RowId": "A_0", "Other": 1}, {"__RowId": "B_0", "Other": 2}, {"__RowId": "C_0", "Other": 3}])
    key_at, str_at, arr_at = struct.unpack_from("<III", good, 4)
    cases = [
        (good[:5], 0),                                                        # the header cut short
        (good[:40], 0),                                                       # the tables cut
        (good[:12] + struct.pack("<I", 0x7fffff00) + good[16:], 0),           # the root past the end
        (good[:4] + struct.pack("<I", 0x7fffff00) + good[8:], 0),             # the key table past the end
        (good[:8] + struct.pack("<I", 0x7fffff00) + good[12:], 0),            # the string table past the end
        (good[:arr_at] + struct.pack("<I", 0xc0 | 0xffffff << 8) + good[arr_at + 4:], 0),   # an array of 16 million rows in a small file
        (byml([{"__RowId": "A_0", "Other": 1}, {"__RowId": 7, "Other": 2}, {"__RowId": "C_0", "Other": 3}]), 2),   # an id that is no string is no event
        (byml([{"Other": 1}, {"Other": 2}]), 0),                              # no row has an id: no table
        (good[:str_at + 4] + struct.pack("<I", 0x7ffffff0) + good[str_at + 8:], 2),   # the first string's offset past the end: that row is lost
        (good[:len(good) - 3], 2),                                            # the last dictionary cut short: that row is lost
        (byml([{"__RowId": "A_0", "Other": 1}, {"__RowId": "B_0", "Other": 2}], ">"), 2),   # the other byte order
        (byml([{"__RowId": "A_0"}, {"__RowId": LONG256}, {"__RowId": "C_0"}]), 2),         # a name past the bound is no event
        (byml([{"__RowId": "Dup_0", "Other": 1}, {"__RowId": "Dup_0", "Other": 2}]), 1),   # one flag, however many rows name it
        (b"", 0),
        (b"\xff" * 64, 0),
        (good[:key_at] + b"\0" * (arr_at - key_at) + good[arr_at:], 0),       # tables wiped: no key names the id
    ]
    out = []
    for i, (data, events) in enumerate(cases):
        path = directory / ("hostile-%d.byml" % i)
        path.write_bytes(data)
        out.append((path, events))
    return out


def no_game_list_in_source(failures):
    """No list of the game's flags in the source: the module holds no run of 32-bit numbers and no name of the game's events."""
    for name in ("coop_scenes.c", "coop_scenes.h"):
        path = ROOT / "host" / name
        if not path.exists():
            failures.append("host/%s does not exist" % name)
            continue
        text = path.read_text(encoding="utf-8")
        if len(re.findall(r"0x[0-9a-fA-F]{8}\b", text)) > 12:
            failures.append("host/%s holds a list of 32-bit numbers (a hash list is game data: made at run time, never kept in the source)" % name)
        for word in re.findall(r"\b(?:Dm|DmF|Npc|Obj)_[A-Z][A-Za-z0-9]+_\d{2,}\b", text):
            failures.append("host/%s names an event of the game: %s" % (name, word))


# broken copies of host/coop_scenes.c (anchor, replacement), each once in the source: the driver must fail every one (python -I -B tests/test_coop_scenes.py --mutations)
MUTATIONS = {
    "any-naming-is-free": ("if (kinds[k].own_flow && in_flow ?", "if (kinds[k].own_flow ?"),
    "own-flow-off": ("if (kinds[k].own_flow && in_flow ?", "if (0 && kinds[k].own_flow && in_flow ?"),
    "other-kinds-own-flow": ("if (kinds[k].own_flow && in_flow ?", "if (in_flow ?"),
    "a-non-flow-file-is-a-flow": ("!strncmp(t.f[i].path, FLOW_FOLDER, sizeof FLOW_FOLDER - 1)", "!strncmp(t.f[i].path, \"\", 0)"),
    "two-flows-are-one": ("if (files_of >= 2) {", "if (files_of >= 3) {"),
    "a-flow-twice-is-two": ("files_of += j == i || flowed.v[j] != flowed.v[j - 1], j++;", "files_of += 1, j++;"),
    "one-flow-is-named": ("if (files_of >= 2) {", "if (files_of >= 1) {"),
    "named-elsewhere-counted-own": ("if (!named.n || !bsearch(&own.v[i], named.v, named.n, sizeof *named.v, cmp32)) flow_only++;", "flow_only++;"),
    "kinds-not-in-the-key": ("        h = fnv32(h, &files->kinds[i].hash, sizeof files->kinds[i].hash), h = fnv32(h, &files->kinds[i].length, sizeof files->kinds[i].length),\n        h = fnv32(h, &files->kinds[i].own_flow, sizeof files->kinds[i].own_flow);", "        h = fnv32(h, &files->kinds[i].hash, sizeof files->kinds[i].hash), h = fnv32(h, &files->kinds[i].length, sizeof files->kinds[i].length);"),
    "flow-only-not-kept": ("put32(b + 24, (uint32_t)s->nnamed), put32(b + 28, s->flow_only);", "put32(b + 24, (uint32_t)s->nnamed), put32(b + 28, 0);"),
}


def mutations(args, temp, expected, root, bad):
    """Every broken copy of coop_scenes.c is compiled with the driver (no sanitizers: a broken copy only has to fail its checks); each must exit non-zero."""
    source = (ROOT / "host" / "coop_scenes.c").read_text(encoding="utf-8")
    failed = []
    for name, (old, new) in sorted(MUTATIONS.items()):
        if source.count(old) != 1:
            failed.append("%s: anchor missing or ambiguous (%d)" % (name, source.count(old)))
            continue
        folder = temp / ("mut-" + name)
        folder.mkdir()
        (folder / "coop_scenes.c").write_text(source.replace(old, new, 1), encoding="utf-8")
        exe = folder / "driver.exe"
        r = subprocess.run([args.cc, "-std=gnu11", "-O1", "-g", "-w", "-I" + str(ROOT / "host"), str(ROOT / "tests" / "coop_scenes_test.c"), str(folder / "coop_scenes.c"), "-o", str(exe)],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            failed.append("%s: does not compile: %s" % (name, (r.stdout + r.stderr)[:200]))
            continue
        r = subprocess.run([str(exe), str(root), str(expected)] + [str(p) for p, _ in bad], capture_output=True, text=True, timeout=300)
        print("%s: %s" % ("CAUGHT" if r.returncode else "SURVIVED", name))
        if not r.returncode:
            failed.append("%s survived" % name)
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    parser.add_argument("--mutations", action="store_true", help="also compile broken copies of host/coop_scenes.c; each must fail the driver")
    args = parser.parse_args()
    assert murmur3("") == 0 and murmur3("test") == 0xba6bd213 and murmur3("Hello, world!") == 0xc0363e43
    assert murmur3("The quick brown fox jumps over the lazy dog") == 0x2e4ff723 and murmur3("SelectedCaptionIndex") == 0x1a49c4f6
    failures = []
    no_game_list_in_source(failures)
    with tempfile.TemporaryDirectory(prefix="longshot-coop-scenes-") as temp:
        temp = Path(temp)
        numbers, scenes, named = expectations()
        (temp / "root.bin").write_bytes(container(build()))
        bad = hostile(temp)
        lines = ["%s %d" % (k, v) for k, v in numbers.items()] + ["scene %x" % h for h in scenes] + ["named %x" % h for h in named] + ["kind %x %d %d" % (murmur3(k), len(k), k in OWN_FLOW) for k in KINDS]
        lines += ["hostile-%d %d" % (i, events) for i, (_, events) in enumerate(bad)]
        (temp / "expected.txt").write_text("\n".join(lines) + "\n")
        exe = temp / "coop_scenes_test.exe"
        host = ROOT / "host"
        base = [args.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(host), str(ROOT / "tests" / "coop_scenes_test.c"),
                str(host / "coop_scenes.c"), "-o", str(exe)]
        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [["-D_CRT_SECURE_NO_WARNINGS", "-D_CRT_NONSTDC_NO_DEPRECATE"]]
        for i, extra in enumerate(tries):
            r = subprocess.run(base + extra, capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
                break
            if i + 1 == len(tries):
                print(r.stdout + r.stderr)
                print("FAIL: the fixture does not compile")
                return 1
        r = subprocess.run([str(exe), str(temp / "root.bin"), str(temp / "expected.txt")] + [str(p) for p, _ in bad], capture_output=True, text=True,
                           timeout=300)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            failures.append("tests/coop_scenes_test.c exited %d" % r.returncode)
        elif args.mutations:
            failures += mutations(args, temp, temp / "expected.txt", temp / "root.bin", bad)
    if failures:
        for f in failures:
            print("FAIL: %s" % f)
        return 1
    print("coop_scenes: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
