"""scripts/oot_save_text.py and the to-text / from-text / check-text commands of scripts/longshot_saves.py, game-free: the
text form of a save (docs/user/save-text.md), made-up saves only, built here byte by byte (not with the code under test).

python -I -B tests/test_save_text.py
"""
import contextlib
import copy
import importlib.util
import io
import zipfile
import json
import os
from pathlib import Path
import struct
import shutil
import sys
import tempfile
import unittest
from unittest import mock

# (Linux only: the folder discovery of the save script is the Linux one)
RUN_ALL_SKIP = {
    "windows": "the save script's folder discovery is the Linux one"
               " (on Windows Longshot's saves are in the game folder: --longshot)",
}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import oot_savefile as osf   # noqa: E402
import oot_save_text as text  # noqa: E402

spec = importlib.util.spec_from_file_location("longshot_saves", ROOT / "scripts" / "longshot_saves.py")
oot = importlib.util.module_from_spec(spec)
spec.loader.exec_module(oot)

REV = 2982123
MAGIC = 0x01020304
TAIL = {"progress": 0xA3DB7114, "caption": 0x26F3523B, "account": 0xBE9F04BD, "options": 0xA60BA395}
PICTURES = text.Pictures(size=oot.jpeg_size, grey=oot.grey_jpeg)
H = osf.murmur3
UID = "5a3c9e1f0b7d24680000000000000001"


# ---- made-up native files, packed here by hand: the table in 32 groups, the data section, the keys ----
G = {"Bool": 1, "BoolArray": 2, "Int": 3, "IntArray": 4, "Float": 5, "FloatArray": 6, "Enum": 7, "EnumArray": 8,
     "Vector3": 11, "String32": 15, "String64": 17, "String64Array": 18, "Binary": 19, "BinaryArray": 20, "UInt": 21,
     "UIntArray": 22, "Int64": 23, "Int64Array": 24, "UInt64": 25, "UInt64Array": 26, "WString16Array": 28}


def native(groups, role, keys=None, revision=REV, extra=b"", tail=None):
    """groups: {group number: [(hash, value)]}, value an int (the table word) or bytes (a span of the data section)."""
    n = sum(len(v) for v in groups.values()) + 32 + 1
    start = 0x28 + 8 * n
    table, data = bytearray(), bytearray()
    for g in range(1, 33):
        for h, v in groups.get(g, []):
            word = v
            if isinstance(v, bytes):
                word = start + len(data)
                data += v
            table += struct.pack("<II", h, word)
        table += struct.pack("<II", 0, g)
    table += struct.pack("<II", TAIL[role] if tail is None else tail, start + len(data) if keys is not None else 0)
    out = bytearray(struct.pack("<III", MAGIC, revision, start) + extra.ljust(28, b"\0") + table + data)
    if keys is not None:
        out += struct.pack("<%dQ" % (len(keys) + 1), *sorted(keys), 0)
    return bytes(out)


def u32(*v):
    return struct.pack("<%dI" % len(v), *v)


def i32(*v):
    return struct.pack("<%di" % len(v), *v)


def f32(*v):
    return struct.pack("<%df" % len(v), *v)


def padded(s, n):
    raw = s.encode()
    return raw + bytes(n - len(raw))


def bool_words(bits):
    words = [0] * -(-len(bits) // 32)
    for i, b in enumerate(bits):
        words[i // 32] |= int(b) << (i % 32)
    return u32(len(bits), *words)


def made_progress(**over):
    """One slot's progress.sav with every type the real ones have, plus a group nobody names (9)."""
    g = {
        1: [(H("Made.Flag.A"), 1), (H("Made.Flag.B"), 0), (H("Made.Flag.Odd"), 2), (H("Sequence_IsChildhood"), 1),
            (H("IsGameClear"), 0)],
        2: [(H("Made.Bits.Short"), bool_words([1, 0, 1, 1, 0, 0, 1])), (H("Made.Bits.Long"), bool_words([i % 3 == 0 for i in range(40)]))],
        3: [(H("PlayerStatus.MaxLife"), 80), (H("PlayerStatus.Life"), 67), (H("PlayerStatus.CurrentRupee"), 250),
            (H("Made.Int.Negative"), 0xFFFFFFFB), (H("System_CurrentBancIndex"), 1)],
        4: [(H("Made.Ints"), u32(4) + i32(3, -4, 5, 600000)), (H("Made.Ints.Empty"), u32(0))],
        5: [(H("Made.Float.Tenth"), struct.unpack("<I", f32(0.1))[0]), (H("Made.Float.Neg"), struct.unpack("<I", f32(-2.5))[0]),
            (H("Made.Float.Tiny"), struct.unpack("<I", f32(1e-7))[0]), (H("Made.Float.NaN"), 0x7FC00000),
            (H("Made.Float.NegZero"), 0x80000000)],
        6: [(H("Made.Floats"), u32(2) + f32(1.5, 0.25))],
        7: [(H("Made.Enum"), H("Complete"))],
        8: [(H("Made.Enums"), u32(2, H("Ready"), H("Complete")))],
        9: [(H("Made.Unnamed.Group"), u32(7, 8, 9))],
        11: [(H("PlayerStatus.SavePos"), f32(1.5, 142.25, -24.5))],
        15: [(H("Made.String32"), padded("Hello", 32))],
        17: [(H("Sequence_CurrentBanc"), padded("KokiriForest/Made_Child", 64)), (H("Made.String64"), padded("", 64))],
        18: [(H("Made.Strings"), u32(2) + padded("one", 64) + padded("two", 64))],
        19: [(H("Made.Blob"), u32(5) + bytes([0, 255, 1, 2, 3])), (H("Made.Blob.Empty"), u32(0))],
        20: [(H("Made.Blobs"), u32(3) + u32(2) + b"\x01\x02" + u32(0) + u32(1) + b"\x09")],
        21: [(H("Made.UInt"), 4000000000)],
        22: [(H("Made.UInts"), u32(2, 7, 4000000001))],
        23: [(H("Made.Int64"), struct.pack("<q", -5))],
        24: [(H("Made.Int64s"), u32(2) + struct.pack("<2q", -(1 << 62), 1 << 62))],
        25: [(H("Made.UInt64"), struct.pack("<Q", (1 << 64) - 1)), (0xEF10B80F, struct.pack("<Q", 3 << 32 | (7 * 3600 + 30 * 60)))],
        26: [(H("Made.UInt64s"), u32(1) + struct.pack("<Q", 12345678901234))],
        28: [(H("Made.Wide"), u32(2) + "Zelda".encode("utf-16-le").ljust(32, b"\0") + bytes(32))],
    }
    g.update(over.pop("groups", {}))
    keys = over.pop("keys", [0x0123456789ABCDEF, 5, 0xFFFFFFFFFFFFFFF0, 77])
    return native(g, "progress", keys=keys, **over)


DATE = {"Year": 2026, "Month": 11, "Day": 14, "Hour": 9, "Minute": 41, "Second": 7}


def made_caption(jpeg=None, **over):
    jpeg = jpeg if jpeg is not None else oot.grey_jpeg(543, 306, level=200)   # (a made-up picture: not the scrubber's grey)
    g = {
        1: [(H("CaptionData.IsClear"), 0), (H("CaptionData.Item.Item_Melody_TimeSong"), 1)],
        3: [(H("CaptionData.MaxLife"), 80), (H("CaptionData.Life"), 67), (H("CaptionData.CurrentRupee"), 250)] +
           [(H("CaptionData.Date." + k), v) for k, v in DATE.items()],
        11: [(H("CaptionData.Pos"), f32(1.5, 142.25, -24.5))],
        17: [(H("CaptionData.LocationName"), padded("KokiriForest", 64)), (H("Made.Caption.Map"), padded("KokiriForest/Made_Child", 64))],
        19: [(H("Made.Caption.Picture"), u32(len(jpeg)) + jpeg)],
    }
    g.update(over.pop("groups", {}))
    return native(g, "caption", **over)


def made_account():
    return native({1: [(H("IsGameClearAtLeastOnce"), 1), (H("Made.Account.Flag"), 0)]}, "account")


def made_options():
    return native({1: [(H("Made.Option.Rumble"), 1)], 3: [(H("Made.Option.Speed"), 2)], 7: [(H("OptionData.VoiceLanguage"), H("English"))]},
                  "options")


def hex8(h):
    return "%08x" % h


# ======================================================================================================== the codec
class Codec(unittest.TestCase):
    def test_progress_comes_back_byte_for_byte(self):
        data = made_progress()
        file, revision = text.read_native(data, "progress", PICTURES)
        self.assertEqual(revision, REV)
        self.assertEqual(text.build_native(file, "progress", revision, PICTURES), data)
        # (through the text and back)
        again = json.loads(json.dumps(file))
        self.assertEqual(text.build_native(again, "progress", revision, PICTURES), data)

    def test_the_header_bytes_and_group_names(self):
        file, _ = text.read_native(made_progress(), "progress", PICTURES)
        self.assertEqual(file["tail"], "a3db7114")
        self.assertNotIn("header_extra", file)
        # (the groups come in the file's order; the one nobody names is raw)
        order = [G.get(t, 9) for t in file["flags"]]
        self.assertEqual(order, sorted(order))
        self.assertEqual(set(file["flags"]) - set(G), {"Group09"})
        self.assertEqual(file["flags"]["Group09"], [[hex8(H("Made.Unnamed.Group")), {"raw": u32(7, 8, 9).hex()}]])

    def test_values_by_type(self):
        f = text.read_native(made_progress(), "progress", PICTURES)[0]["flags"]
        e = {t: {h: v for h, v, *_ in entries} for t, entries in f.items()}
        self.assertEqual(e["Bool"][hex8(H("Made.Flag.A"))], True)
        self.assertEqual(e["Bool"][hex8(H("Made.Flag.B"))], False)
        self.assertEqual(e["Bool"][hex8(H("Made.Flag.Odd"))], 2)               # (a word that is not 0 or 1 stays a number)
        self.assertEqual(e["Int"][hex8(H("Made.Int.Negative"))], -5)
        self.assertEqual(e["UInt"][hex8(H("Made.UInt"))], 4000000000)
        self.assertEqual(e["Float"][hex8(H("Made.Float.Tenth"))], 0.1)         # (the shortest text that is the same 32-bit float)
        self.assertEqual(e["Float"][hex8(H("Made.Float.Tiny"))], 1e-07)
        self.assertEqual(e["Float"][hex8(H("Made.Float.NaN"))], {"f32": "7fc00000"})
        self.assertEqual(str(e["Float"][hex8(H("Made.Float.NegZero"))]), "-0.0")
        self.assertEqual(e["Enum"][hex8(H("Made.Enum"))], hex8(H("Complete")))
        self.assertEqual(e["EnumArray"][hex8(H("Made.Enums"))], [hex8(H("Ready")), hex8(H("Complete"))])
        self.assertEqual(e["BoolArray"][hex8(H("Made.Bits.Short"))], [True, False, True, True, False, False, True])
        self.assertEqual(len(e["BoolArray"][hex8(H("Made.Bits.Long"))]), 40)
        self.assertEqual(e["IntArray"][hex8(H("Made.Ints"))], [3, -4, 5, 600000])
        self.assertEqual(e["IntArray"][hex8(H("Made.Ints.Empty"))], [])
        self.assertEqual(e["FloatArray"][hex8(H("Made.Floats"))], [1.5, 0.25])
        self.assertEqual(e["Vector3"][hex8(H("PlayerStatus.SavePos"))], [1.5, 142.25, -24.5])
        self.assertEqual(e["String32"][hex8(H("Made.String32"))], "Hello")
        self.assertEqual(e["String64Array"][hex8(H("Made.Strings"))], ["one", "two"])
        self.assertEqual(e["Binary"][hex8(H("Made.Blob"))], {"base64": "AP8BAgM="})
        self.assertEqual(e["BinaryArray"][hex8(H("Made.Blobs"))], [{"base64": "AQI="}, {"base64": ""}, {"base64": "CQ=="}])
        self.assertEqual(e["Int64"][hex8(H("Made.Int64"))], "-5")            # (64-bit numbers are text: JSON readers keep 53 bits)
        self.assertEqual(e["Int64Array"][hex8(H("Made.Int64s"))], [str(-(1 << 62)), str(1 << 62)])
        self.assertEqual(e["UInt64"][hex8(H("Made.UInt64"))], str((1 << 64) - 1))
        self.assertEqual(e["UInt64Array"][hex8(H("Made.UInt64s"))], ["12345678901234"])
        self.assertEqual(e["UIntArray"][hex8(H("Made.UInts"))], [7, 4000000001])
        self.assertEqual(e["WString16Array"][hex8(H("Made.Wide"))], ["Zelda", ""])

    def test_the_keys_are_sorted_hex_and_the_table_offset_is_not_kept(self):
        file, _ = text.read_native(made_progress(), "progress", PICTURES)
        self.assertEqual(file["keys"], ["0000000000000005", "000000000000004d", "0123456789abcdef", "fffffffffffffff0"])
        self.assertNotIn("keys_at", json.dumps(file))

    def test_an_empty_key_run_and_no_key_run(self):
        data = made_progress(keys=[])
        file, rev = text.read_native(data, "progress", PICTURES)
        self.assertEqual(file["keys"], [])
        self.assertEqual(text.build_native(file, "progress", rev, PICTURES), data)
        data = made_account()
        file, rev = text.read_native(data, "account", PICTURES)
        self.assertNotIn("keys", file)
        self.assertEqual(text.build_native(file, "account", rev, PICTURES), data)

    def test_header_bytes_this_tool_does_not_know_are_kept(self):
        data = made_progress(extra=b"\0" * 8 + b"\x01\x02\x03\x04")
        file, rev = text.read_native(data, "progress", PICTURES)
        self.assertEqual(file["header_extra"], ("00" * 8 + "01020304").ljust(56, "0"))
        self.assertEqual(text.build_native(file, "progress", rev, PICTURES), data)

    def test_a_string_with_what_the_game_left_after_its_end_keeps_both(self):
        # (the game does not clear a string's buffer: "Armor_GlassTruth" written over a longer one leaves its tail)
        span = b"Armor_GlassTruth\0er\0n".ljust(64, b"\0")
        data = made_progress(groups={17: [(H("Made.Residue"), span)], 18: [(H("Made.Residues"), u32(2) + span + padded("x", 64))]})
        file, rev = text.read_native(data, "progress", PICTURES)
        self.assertEqual(file["flags"]["String64"], [[hex8(H("Made.Residue")), {"string": "Armor_GlassTruth", "residue": b"er\0n".hex()}]])
        self.assertEqual(file["flags"]["String64Array"][0][1], [{"string": "Armor_GlassTruth", "residue": b"er\0n".hex()}, "x"])
        self.assertEqual(text.build_native(json.loads(json.dumps(file)), "progress", rev, PICTURES), data)
        # (the plain fields read the text, not the residue)
        caption = made_caption(groups={17: [(H("CaptionData.LocationName"), b"KokiriForest\0old".ljust(64, b"\0"))]})
        progress, _ = text.read_native(made_progress(), "progress", PICTURES)
        self.assertEqual(text.summary(progress, text.read_native(caption, "caption", PICTURES)[0])["place"], {"scene": "KokiriForest"})

    def test_a_value_that_is_not_laid_out_as_expected_is_kept_as_raw_bytes_and_still_comes_back(self):
        for odd in (b"\xff\xfe".ljust(64, b"\0"),                  # (no text before the end)
                    b"a" * 64):                                     # (no end)
            data = made_progress(groups={17: [(H("Made.Odd"), odd)]})
            file, rev = text.read_native(data, "progress", PICTURES)
            self.assertEqual(file["flags"]["String64"], [[hex8(H("Made.Odd")), {"raw": odd.hex()}]])
            self.assertEqual(text.build_native(file, "progress", rev, PICTURES), data)

    def test_the_picture_of_a_caption_is_not_kept_and_a_grey_one_is_made(self):
        picture = oot.grey_jpeg(543, 306, level=200)
        data = made_caption(jpeg=picture)
        file, rev = text.read_native(data, "caption", PICTURES)
        self.assertEqual(file["flags"]["Binary"], [[hex8(H("Made.Caption.Picture")), {"picture": {"width": 543, "height": 306}}]])
        self.assertNotIn("/9j/", json.dumps(file))                         # (no JPEG, base64 or hex, anywhere)
        self.assertNotIn(picture[:40].hex(), json.dumps(file))
        out = text.build_native(file, "caption", rev, PICTURES)
        self.assertNotEqual(out, data)
        self.assertEqual(out, made_caption(jpeg=oot.grey_jpeg(543, 306)))    # (the same file with the scrubber's grey picture)

    def test_a_picture_that_is_no_jpeg_is_not_taken_for_one(self):
        data = made_caption(jpeg=b"not a picture")
        file, rev = text.read_native(data, "caption", PICTURES)
        self.assertEqual(file["flags"]["Binary"][0][1], {"base64": "bm90IGEgcGljdHVyZQ=="})
        self.assertEqual(text.build_native(file, "caption", rev, PICTURES), data)

    def test_a_big_picture_is_refused(self):
        data = made_caption(jpeg=oot.grey_jpeg(4000, 4000))
        with self.assertRaisesRegex(text.Fail, "picture is 4000x4000"):
            text.read_native(data, "caption", PICTURES)

    def test_every_file_kind_reads(self):
        for role, data in (("account", made_account()), ("options", made_options())):
            file, rev = text.read_native(data, role, PICTURES)
            self.assertEqual(text.build_native(file, role, rev, PICTURES), data)

    # -- refusals on a native file
    def refused(self, data, why, role="progress"):
        with self.assertRaisesRegex(text.Fail, why):
            text.read_native(data, role, PICTURES)

    def test_native_refusals(self):
        good = made_progress()
        self.refused(b"", "not a save file")
        self.refused(b"\x00" * 100, "no save header")
        self.refused(good[:-3], "key table")
        self.refused(good[:100], "outside the file")
        # a file of another kind
        self.refused(good, "not a caption save file", role="caption")
        self.refused(made_caption(), "not a progress save file")
        self.refused(made_progress(tail=0x12345678), "not a progress save file")
        # the groups out of order
        table = bytearray(good)
        o = 0x28
        while struct.unpack_from("<I", table, o)[0] or struct.unpack_from("<I", table, o + 4)[0] != 2:
            o += 8
        struct.pack_into("<I", table, o + 4, 5)
        self.refused(bytes(table), "group 5 closes where 2 was expected")
        # the same hash twice
        dup = made_progress(groups={3: [(H("PlayerStatus.MaxLife"), 80), (H("PlayerStatus.MaxLife"), 81)]})
        self.refused(dup, "is in the table twice")
        # a gap in the data section, a value that overlaps another, data offsets out of order
        data = bytearray(good)
        start = struct.unpack_from("<I", data, 8)[0]
        o = 0x28
        found = 0
        while found < 2:
            h, w = struct.unpack_from("<II", data, o)
            if h == H("Made.Bits.Short") or h == H("Made.Bits.Long"):
                found += 1
                struct.pack_into("<I", data, o + 4, w + 4 if found == 1 else w)
            o += 8
        self.refused(bytes(data), "data section")
        # a data section that does not start where the table ends
        bad = good[:8] + struct.pack("<I", struct.unpack_from("<I", good, 8)[0] - 8) + good[12:]
        self.refused(bad, "table")

    def test_keys_must_be_what_the_game_writes(self):
        data = bytearray(made_progress(keys=[1, 2, 3]))
        data[-16:-8], data[-24:-16] = data[-24:-16], data[-16:-8]    # two keys swapped: not sorted
        self.refused(bytes(data), "not sorted")

    def test_a_bad_hash_in_the_text_is_refused(self):
        file, rev = text.read_native(made_progress(), "progress", PICTURES)
        for bad in ("xyz", "123", "123456789", "0x123456", 5, None):
            broken = copy.deepcopy(file)
            broken["flags"]["Bool"][0][0] = bad
            with self.assertRaisesRegex(text.Fail, "hash"):
                text.build_native(broken, "progress", rev, PICTURES)

    def test_a_flag_twice_in_the_text_is_refused(self):
        file, rev = text.read_native(made_progress(), "progress", PICTURES)
        file["flags"]["Int"].append(copy.deepcopy(file["flags"]["Bool"][0]))
        with self.assertRaisesRegex(text.Fail, "twice"):
            text.build_native(file, "progress", rev, PICTURES)

    def test_values_the_type_cannot_hold_are_refused(self):
        file, rev = text.read_native(made_progress(), "progress", PICTURES)

        def with_value(t, v):
            broken = copy.deepcopy(file)
            broken["flags"][t][0][1] = v
            return broken

        for t, v in (("Int", 2 ** 31), ("Int", -2 ** 31 - 1), ("Int", 1.5), ("Int", "7"), ("UInt", -1), ("UInt", 2 ** 32),
                     ("Bool", "yes"), ("Float", "1.0"), ("Float", 1e40), ("Enum", "xyz"), ("Enum", 5), ("Int64", 5),
                     ("Int64", str(2 ** 63)), ("UInt64", "-1"), ("Vector3", [1, 2]), ("String64", "x" * 64),
                     ("String64", 5), ("Binary", {"base64": "!!"}), ("Binary", "AAAA"), ("IntArray", [2 ** 31]),
                     ("BoolArray", [1]), ("Group09", {"raw": "zz"})):
            if t not in file["flags"]:
                continue
            with self.assertRaises(text.Fail, msg="%s %r" % (t, v)):
                text.build_native(with_value(t, v), "progress", rev, PICTURES)

    def test_a_type_nobody_knows_is_refused(self):
        file, rev = text.read_native(made_progress(), "progress", PICTURES)
        file["flags"]["Mystery"] = []
        with self.assertRaisesRegex(text.Fail, "Mystery"):
            text.build_native(file, "progress", rev, PICTURES)

    def test_keys_in_the_text_are_sorted_when_built(self):
        file, rev = text.read_native(made_progress(), "progress", PICTURES)
        file["keys"] = list(reversed(file["keys"]))
        self.assertEqual(text.build_native(file, "progress", rev, PICTURES), made_progress())
        file["keys"] = file["keys"] + file["keys"][:1]
        with self.assertRaisesRegex(text.Fail, "twice"):
            text.build_native(file, "progress", rev, PICTURES)
        file["keys"] = ["1234"]
        with self.assertRaisesRegex(text.Fail, "key"):
            text.build_native(file, "progress", rev, PICTURES)


# ===================================================================================================== the document
def made_files(slots=(0, 3), account=True, options=True):
    out = {"slots": {n: (made_progress(), made_caption()) for n in slots}}
    out["account"] = made_account() if account else None
    out["options"] = made_options() if options else None
    return out


def make(**kw):
    f = kw.pop("files", None) or made_files()
    settings = kw.pop("with_settings", False)
    return text.make_document(f["slots"], f["account"] if settings else None, f["options"] if settings else None,
                              PICTURES, **kw)


class Document(unittest.TestCase):
    def test_what_a_document_holds(self):
        doc = make(source_project="hookshot", source_version="2.1.0")
        self.assertEqual(doc["format"], "oot-save-text")
        self.assertEqual(doc["version"], 1)
        self.assertEqual(doc["game"], {"title_id": "0400486024DEC000", "flag_list_revision": REV, "version": "1.1.1",
                                       "build": "e0f3ccfa"})
        prov = doc["provenance"]
        self.assertEqual((prov["source_project"], prov["source_project_version"]), ("hookshot", "2.1.0"))
        self.assertEqual(prov["converter"], "longshot_saves.py")
        self.assertEqual(prov["converter_version"], text.CONVERTER_VERSION)
        self.assertEqual(prov["left_out"], {"picture": True, "date": True, "settings": True, "names": False})
        self.assertEqual([s["slot"] for s in doc["slots"]], [0, 3])
        self.assertNotIn("account", doc)
        self.assertNotIn("options", doc)

    def test_the_plain_fields(self):
        s = make()["slots"][0]["summary"]
        self.assertEqual(s["hearts"], {"max": 20.0, "current": 16.75})
        self.assertEqual(s["rupees"], 250)
        self.assertEqual(s["age"], "child")
        self.assertEqual(s["area"], "KokiriForest/Made_Child")
        self.assertEqual(s["position"], [1.5, 142.25, -24.5])
        self.assertEqual(s["world_clock"], {"day": 3, "time": "07:30"})
        self.assertEqual(s["cleared"], False)
        self.assertEqual(s["place"], {"scene": "KokiriForest", "map": "KokiriForest/Made_Child"})
        self.assertEqual(s["saved"], "2026-01-01 00:00:00")     # (the date is the scrubber's unless it is kept)
        self.assertNotIn("play_time", s)                        # (the game's saves hold none)

    def test_the_date_is_kept_on_request_and_nothing_else_changes(self):
        kept = make(keep_date=True)
        self.assertEqual(kept["slots"][0]["summary"]["saved"], "2026-11-14 09:41:07")
        self.assertEqual(kept["provenance"]["left_out"]["date"], False)
        reset = make()
        a, b = kept["slots"][0]["caption"], reset["slots"][0]["caption"]
        dates = {hex8(H("CaptionData.Date." + k)) for k in DATE}
        strip = lambda f: [[h, v] for h, v, *_ in f["flags"]["Int"] if h not in dates]   # noqa: E731
        self.assertEqual(strip(a), strip(b))
        # (the six fields of the date, as the scrubber sets them)
        got = {h: v for h, v, *_ in b["flags"]["Int"] if h in dates}
        self.assertEqual(got, {hex8(H("CaptionData.Date." + k)): v for k, v in
                               dict(Year=2026, Month=1, Day=1, Hour=0, Minute=0, Second=0).items()})

    def test_deterministic(self):
        self.assertEqual(text.dumps(make()), text.dumps(make()))
        doc = make()
        self.assertEqual(text.dumps(text.loads(text.dumps(doc))), text.dumps(doc))

    def test_it_is_plain_json_with_one_flag_to_a_line(self):
        out = text.dumps(make())
        doc = json.loads(out)
        self.assertEqual(doc["format"], "oot-save-text")
        line = next(l for l in out.splitlines() if hex8(H("Made.Flag.A")) in l)
        self.assertEqual(line.strip().rstrip(","), '["%s", true]' % hex8(H("Made.Flag.A")))
        self.assertTrue(out.endswith("\n"))
        out.encode("ascii")                                      # (ASCII only: no editor guesses wrong)

    def test_nothing_of_the_game_nor_the_player_is_in_it(self):
        files = made_files()
        out = text.dumps(make(files=files, keep_date=False))
        self.assertNotIn("/9j/", out)
        self.assertNotIn(oot.grey_jpeg(543, 306, level=200)[:16].hex(), out)
        self.assertNotIn(UID, out)
        self.assertNotIn("slot_", out)
        for member in ("account", "options"):
            self.assertNotIn('"%s"' % member, out)

    def test_names_only_when_known(self):
        doc = make()
        self.assertEqual(doc["names"][hex8(H("PlayerStatus.MaxLife"))], "PlayerStatus.MaxLife")   # (the ones the tool reads)
        self.assertNotIn(hex8(H("Made.Flag.A")), doc["names"])
        named = make(names=["Made.Flag.A", "Not.In.The.Save"])
        self.assertEqual(named["names"][hex8(H("Made.Flag.A"))], "Made.Flag.A")
        self.assertNotIn(hex8(H("Not.In.The.Save")), named["names"])                              # (only what the file has)
        none = make(include_names=False)
        self.assertNotIn("names", none)
        self.assertEqual(none["provenance"]["left_out"]["names"], True)

    def test_settings_go_in_on_request(self):
        doc = make(with_settings=True)
        self.assertIn("account", doc)
        self.assertIn("options", doc)
        self.assertEqual(doc["provenance"]["left_out"]["settings"], False)
        files = text.document_files(doc, PICTURES)
        self.assertEqual(files.account, made_account())
        self.assertEqual(files.options, made_options())

    def test_a_document_makes_the_same_files_again(self):
        f = made_files()
        doc = text.loads(text.dumps(make(files=f)))
        files = text.document_files(doc, PICTURES)
        self.assertEqual(files.revision, REV)
        self.assertEqual(sorted(files.slots), [0, 3])
        for n in (0, 3):
            progress, caption = files.slots[n]
            self.assertEqual(progress, made_progress())                    # (progress.sav: byte for byte)
            # (caption.sav: the grey picture and the scrubbed date)
            want = made_caption(jpeg=oot.grey_jpeg(543, 306), groups={3: [
                (H("CaptionData.MaxLife"), 80), (H("CaptionData.Life"), 67), (H("CaptionData.CurrentRupee"), 250),
                (H("CaptionData.Date.Year"), 2026), (H("CaptionData.Date.Month"), 1), (H("CaptionData.Date.Day"), 1),
                (H("CaptionData.Date.Hour"), 0), (H("CaptionData.Date.Minute"), 0), (H("CaptionData.Date.Second"), 0)]})
            self.assertEqual(caption, want)

    def test_with_the_date_kept_a_caption_differs_from_the_original_in_the_picture_alone(self):
        doc = text.loads(text.dumps(make(keep_date=True)))
        caption = text.document_files(doc, PICTURES).slots[0][1]
        self.assertEqual(caption, made_caption(jpeg=oot.grey_jpeg(543, 306)))

    # -- what a document must be
    def refused(self, mutate, why, **kw):
        doc = json.loads(text.dumps(make(**kw)))
        mutate(doc)
        with self.assertRaisesRegex(text.Fail, why):
            text.document_files(text.loads(json.dumps(doc)), PICTURES)

    def test_refusals(self):
        self.refused(lambda d: d.update(format="something-else"), "not an oot-save-text file")
        self.refused(lambda d: d.update(version=2), "version 2.*newer")
        self.refused(lambda d: d.update(version=0), "version")
        self.refused(lambda d: d.update(version="1"), "version")
        self.refused(lambda d: d.pop("game"), "game")
        self.refused(lambda d: d["game"].update(title_id="0100000000010000"), "another game")
        self.refused(lambda d: d["game"].update(flag_list_revision="x"), "flag_list_revision")
        self.refused(lambda d: d.pop("slots"), "slots")
        self.refused(lambda d: d.update(slots=[]), "no slots")
        self.refused(lambda d: d["slots"].append(copy.deepcopy(d["slots"][0])), "slot 0 twice")
        self.refused(lambda d: d["slots"][0].update(slot=-1), "slot number")
        self.refused(lambda d: d["slots"][0].update(slot=1000), "slot number")
        self.refused(lambda d: d["slots"][0].update(slot="0"), "slot number")
        self.refused(lambda d: d["slots"][0].pop("progress"), "slot 0 has no progress")
        self.refused(lambda d: d["slots"][0].pop("caption"), "slot 0 has no caption")
        self.refused(lambda d: d["slots"][0]["progress"].pop("flags"), "flags")
        self.refused(lambda d: d["slots"][0]["progress"]["flags"]["Bool"].append(["1234", True]), "hash")
        self.refused(lambda d: d["slots"][0]["progress"].update(tail="12345678"), "not a progress save file")
        self.refused(lambda d: d["slots"][0]["progress"].pop("tail"), "tail")
        self.refused(lambda d: d["slots"][0]["caption"]["flags"].pop("Binary"), "picture")

    def test_a_hash_the_table_keeps_for_itself_is_not_a_flag(self):
        # (0 would write a second end of a group, and the hash of a kind of file is where a reader stops: a file nothing can read)
        for hash_ in (0, 0xA3DB7114, 0x26F3523B, 0xBE9F04BD, 0xA60BA395):
            for member in ("progress", "caption"):
                with self.subTest(hash=hex8(hash_), file=member):
                    self.refused(lambda d: d["slots"][0][member]["flags"]["Bool"].append([hex8(hash_), True]),
                                 "%08x is a hash the table keeps for itself" % hash_)

    def test_an_empty_raw_value_is_refused(self):
        for member, t in (("progress", "String64"), ("progress", "Group09"), ("caption", "String64"), ("caption", "Binary")):
            with self.subTest(file=member, type=t):
                self.refused(lambda d: d["slots"][0][member]["flags"][t].append(["0badf00d", {"raw": ""}]), "raw value is empty")

    def test_a_file_this_tool_cannot_read_back_is_not_made(self):
        jpeg = oot.grey_jpeg(4000, 4000)    # (kept as raw bytes it passes every check of its own; read as a picture it is refused)
        self.refused(lambda d: d["slots"][0]["caption"]["flags"]["Binary"].append(["0badf00d", {"raw": (u32(len(jpeg)) + jpeg).hex()}]),
                     "read back")

    def test_another_game_version_is_refused_unless_asked(self):
        data = made_progress(revision=REV + 1)
        files = {"slots": {0: (data, made_caption(revision=REV + 1))}, "account": None, "options": None}
        doc = text.loads(text.dumps(text.make_document(files["slots"], None, None, PICTURES)))
        self.assertEqual(doc["game"]["flag_list_revision"], REV + 1)
        self.assertNotIn("version", doc["game"])                  # (no game version is claimed for a revision nobody knows)
        with self.assertRaisesRegex(text.Fail, "another game version.*%d" % (REV + 1)):
            text.document_files(doc, PICTURES)
        got = text.document_files(doc, PICTURES, other_version=True)
        self.assertEqual(got.slots[0][0], data)
        # (and the revision the file was written with is what every file in it says)
        self.assertEqual(struct.unpack_from("<I", got.slots[0][1], 4)[0], REV + 1)

    def test_a_document_must_agree_with_itself_about_the_game_version(self):
        mixed = {"slots": {0: (made_progress(), made_caption(revision=REV + 1))}}
        with self.assertRaisesRegex(text.Fail, "different game versions"):
            text.make_document(mixed["slots"], None, None, PICTURES)

    def test_the_summary_is_not_trusted_but_a_lie_is_told(self):
        doc = json.loads(text.dumps(make()))
        doc["slots"][0]["summary"]["rupees"] = 999
        doc["slots"][0]["summary"]["hearts"]["max"] = 3
        loaded = text.loads(json.dumps(doc))
        self.assertEqual(text.document_files(loaded, PICTURES).slots[0][0], made_progress())   # (the flags are what count)
        warned = text.document_problems(loaded)
        self.assertTrue(any("rupees" in w for w in warned), warned)
        self.assertTrue(any("hearts" in w for w in warned), warned)
        self.assertEqual(text.document_problems(text.loads(text.dumps(make()))), [])

    def test_a_name_that_is_not_the_hash_is_told(self):
        doc = json.loads(text.dumps(make()))
        doc["names"][hex8(H("PlayerStatus.MaxLife"))] = "Some.Other.Name"
        self.assertTrue(any("Some.Other.Name" in w for w in text.document_problems(text.loads(json.dumps(doc)))))

    # -- a String64 the game left with no end is not text: it stays raw bytes and the summary does not read it
    def raw_files(self, location="KokiriForest", maps=(), area="KokiriForest/Made_Child"):
        """One slot whose strings are given as bytes (text is padded to 64; anything else is used as it is)."""
        pad = lambda s: padded(s, 64) if isinstance(s, str) else s
        caption = made_caption(jpeg=oot.grey_jpeg(543, 306),
                               groups={17: [(H("CaptionData.LocationName"), pad(location))] + [(H("Made.Caption.Map.%d" % i), pad(m)) for i, m in enumerate(maps)]})
        progress = made_progress(groups={17: [(H("Sequence_CurrentBanc"), pad(area)), (H("Made.String64"), padded("", 64))]})
        return progress, caption, {"slots": {0: (progress, caption)}, "account": None, "options": None}

    def test_a_raw_string_in_a_caption_is_kept_and_the_document_comes_back_as_the_file(self):
        progress, caption, files = self.raw_files(maps=[b"a" * 64])          # (no end: not a string)
        doc = make(files=files, keep_date=True)                               # (no KeyError)
        strings = dict(doc["slots"][0]["caption"]["flags"]["String64"])
        self.assertEqual(strings[hex8(H("Made.Caption.Map.0"))], {"raw": (b"a" * 64).hex()})
        self.assertEqual(doc["slots"][0]["summary"]["place"], {"scene": "KokiriForest"})
        self.assertNotIn("raw", json.dumps(doc["slots"][0]["summary"]))
        again = text.document_files(text.loads(text.dumps(doc)), PICTURES)
        self.assertEqual(again.slots[0], (progress, caption))                # (native to document to native: the same bytes)

    def test_a_decoded_map_beside_a_raw_one_is_still_the_map(self):
        progress, caption, files = self.raw_files(maps=[b"a" * 64, "KokiriForest/Made_Child"])
        doc = make(files=files, keep_date=True)
        self.assertEqual(doc["slots"][0]["summary"]["place"], {"scene": "KokiriForest", "map": "KokiriForest/Made_Child"})

    def test_a_raw_location_and_a_raw_area_are_left_out_of_the_summary_and_kept_in_the_flags(self):
        progress, caption, files = self.raw_files(location=b"b" * 64, maps=["KokiriForest/Made_Child"], area=b"c" * 64)
        doc = make(files=files, keep_date=True)
        summary = doc["slots"][0]["summary"]
        self.assertNotIn("area", summary)
        self.assertNotIn("place", summary)
        self.assertNotIn("raw", json.dumps(summary))
        self.assertEqual(text.document_problems(text.loads(text.dumps(doc))), [])
        self.assertEqual(text.document_files(text.loads(text.dumps(doc)), PICTURES).slots[0], (progress, caption))

    def test_the_summary_of_a_text_with_strings_that_are_not_text_holds_no_place_and_no_area(self):
        names = {hex8(H("Sequence_CurrentBanc")), hex8(H("CaptionData.LocationName"))}
        for odd in ({"raw": "61" * 64}, 5, ["x"], {"string": 5, "residue": ""}):
            doc = json.loads(text.dumps(make()))
            for member in ("progress", "caption"):
                for item in doc["slots"][0][member]["flags"]["String64"]:
                    if item[0] in names:
                        item[1] = odd
            summary = text.summary(doc["slots"][0]["progress"], doc["slots"][0]["caption"])
            self.assertNotIn("area", summary, odd)
            self.assertNotIn("place", summary, odd)
            self.assertNotIn("raw", json.dumps(summary))

    def test_loading_text(self):
        for bad, why in (("", "not JSON"), ("[1]", "an object"), ("{", "not JSON"), ('{"a": 1, "a": 2}', "twice"),
                         ('{"version": NaN}', "not JSON"), ("\xef\xbb\xbf{}", "not JSON")):
            with self.assertRaisesRegex(text.Fail, why):
                text.loads(bad)
        with self.assertRaisesRegex(text.Fail, "larger"):
            with mock.patch.object(text, "MAX_TEXT", 100):
                text.loads(" " * 101)
        # (a byte order mark from an editor is fine in a file: loads takes text)
        text.loads(text.dumps(make()))

    def test_unknown_members_are_ignored_so_a_later_tool_can_add_to_it(self):
        doc = json.loads(text.dumps(make()))
        doc["comment"] = "from a friend"
        doc["slots"][0]["note"] = {"anything": [1, 2]}
        files = text.document_files(text.loads(json.dumps(doc)), PICTURES)
        self.assertEqual(files.slots[0][0], made_progress())


# ====================================================================================================== the commands
def tree(folder):
    return {str(p.relative_to(folder)): p.read_bytes() for p in sorted(folder.rglob("*")) if p.is_file()}


def make_save(folder, slots=(0, 3), settings=True, revision=REV):
    folder.mkdir(parents=True, exist_ok=True)
    if settings:
        (folder / "account.sav").write_bytes(made_account())
        (folder / "option.sav").write_bytes(made_options())
    for n in slots:
        (folder / ("slot_%02d" % n)).mkdir(exist_ok=True)
        (folder / ("slot_%02d" % n) / "progress.sav").write_bytes(made_progress(revision=revision))
        (folder / ("slot_%02d" % n) / "caption.sav").write_bytes(made_caption(revision=revision))


class Commands(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.tmp = Path(self._tmp.name)
        self.home = self.tmp / "home"
        self.data = self.home / ".local" / "share"
        env = mock.patch.dict(os.environ, {"HOME": str(self.home), "USERPROFILE": str(self.home), "XDG_DATA_HOME": str(self.data),
                                           "APPDATA": str(self.home / "AppData" / "Roaming"),
                                           "LOCALAPPDATA": str(self.home / "AppData" / "Local")})
        env.start()
        self.addCleanup(env.stop)
        idle = mock.patch.object(oot, "running_games", return_value=[])
        self.running = idle.start()
        self.addCleanup(idle.stop)
        self.backups = self.tmp / "backups"
        self.out = self.tmp / "save.ootsave.json"
        self.longshot = self.data / "longshot" / "save" / UID
        self.hookshot = self.data / "hookshot" / "save" / UID
        self.relink = self.data / "relink" / "save" / UID
        self.nx2navi = self.home / "Games" / "Ocarina" / "profile" / "save" / "ae73af8a9bd47f57e624ae74374eebc1"

    def run_main(self, *args, backups=True):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = oot.main(list(args) + (["--backup-dir", str(self.backups)] if backups and args[0] == "from-text" else []))
        return code, out.getvalue(), err.getvalue()

    def to_text(self, *args):
        code, out, err = self.run_main("to-text", *args, "--out", str(self.out))
        self.assertEqual(code, 0, err)
        return out

    # -- to-text
    def test_to_text_from_longshot_by_default(self):
        make_save(self.longshot)
        out = self.to_text()
        doc = json.loads(self.out.read_text())
        self.assertEqual([s["slot"] for s in doc["slots"]], [0, 3])
        self.assertEqual(doc["provenance"]["source_project"], "longshot")
        self.assertNotIn("account", doc)
        self.assertIn("2 slot(s)", out)
        self.assertIn(str(self.out), out)

    def test_to_text_from_every_project(self):
        for name, folder in (("hookshot", self.hookshot), ("relink", self.relink), ("nx2navi", self.nx2navi)):
            make_save(folder, slots=(1,))
            self.to_text(name)
            doc = json.loads(self.out.read_text())
            self.assertEqual(doc["provenance"]["source_project"], name)
            self.assertEqual([s["slot"] for s in doc["slots"]], [1])
            self.out.unlink()

    def test_to_text_from_an_emulator_folder_and_from_any_folder(self):
        eden = self.data / "lichii" / "nand" / "user" / "save" / oot.NO_ACCOUNT / "FEDCBA9876543210FEDCBA9876543210" / oot.TITLE
        make_save(eden, slots=(2,))
        self.to_text("lichii")
        self.assertEqual(json.loads(self.out.read_text())["provenance"]["source_project"], "lichii")
        self.out.unlink()
        other = self.tmp / "my-save"
        make_save(other, slots=(4,))
        self.to_text("--from", str(other))
        doc = json.loads(self.out.read_text())
        self.assertEqual([s["slot"] for s in doc["slots"]], [4])
        self.assertEqual(doc["provenance"]["source_project"], None)

    def test_to_text_says_what_it_is_told_about_the_source(self):
        make_save(self.longshot)
        self.to_text("--source-project", "longshot", "--source-version", "v3.0.0-rc.2")
        prov = json.loads(self.out.read_text())["provenance"]
        self.assertEqual((prov["source_project"], prov["source_project_version"]), ("longshot", "v3.0.0-rc.2"))

    def test_to_text_options(self):
        make_save(self.longshot, slots=(0, 1, 2))
        self.to_text("--slot", "1", "--slot", "slot_02", "--settings", "--keep-date", "--no-names")
        doc = json.loads(self.out.read_text())
        self.assertEqual([s["slot"] for s in doc["slots"]], [1, 2])
        self.assertIn("account", doc)
        self.assertIn("options", doc)
        self.assertNotIn("names", doc)
        self.assertEqual(doc["slots"][0]["summary"]["saved"], "2026-11-14 09:41:07")

    def test_to_text_names_file(self):
        make_save(self.longshot)
        names = self.tmp / "names.txt"
        names.write_text("# names to try\nMade.Flag.A\n\nNot.In.The.Save\n")
        self.to_text("--names", str(names))
        doc = json.loads(self.out.read_text())
        self.assertEqual(doc["names"][hex8(H("Made.Flag.A"))], "Made.Flag.A")

    def test_to_text_refusals(self):
        make_save(self.longshot)
        self.out.write_text("mine")
        code, _, err = self.run_main("to-text", "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("already exists", err)
        self.assertEqual(self.out.read_text(), "mine")
        self.assertEqual(self.run_main("to-text", "--out", str(self.out), "--overwrite")[0], 0)
        code, _, err = self.run_main("to-text", "--out", str(self.tmp / "x.json"), "--slot", "5")
        self.assertEqual(code, 1)
        self.assertIn("no slot_05", err)
        code, _, err = self.run_main("to-text", "nowhere", "--out", str(self.tmp / "y.json"))
        self.assertEqual(code, 1)
        self.assertIn("unknown name nowhere", err)
        code, _, err = self.run_main("to-text", "hookshot", "--out", str(self.tmp / "y.json"))
        self.assertEqual(code, 1)
        self.assertIn("no Hookshot save found", err)
        self.assertFalse((self.tmp / "y.json").exists())

    def test_to_text_and_check_text_take_a_save_with_a_raw_string_in_its_caption(self):
        make_save(self.longshot, slots=(0,))
        caption = made_caption(groups={17: [(H("CaptionData.LocationName"), padded("KokiriForest", 64)), (H("Made.Caption.Map"), b"a" * 64)]})
        (self.longshot / "slot_00" / "caption.sav").write_bytes(caption)
        code, out, err = self.run_main("to-text", "--out", str(self.out))
        self.assertEqual((code, err), (0, ""))
        self.assertIn(("61" * 64), self.out.read_text())             # (kept, as raw bytes)
        code, out, err = self.run_main("check-text", str(self.out))
        self.assertEqual((code, err), (0, ""))

    def test_to_text_refuses_a_damaged_slot_and_names_it(self):
        make_save(self.longshot)
        (self.longshot / "slot_03" / "progress.sav").write_bytes(b"damaged")
        code, _, err = self.run_main("to-text", "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("slot_03", err)
        self.assertFalse(self.out.exists())
        # (the other slot alone is fine)
        self.assertEqual(self.run_main("to-text", "--out", str(self.out), "--slot", "0")[0], 0)

    def test_to_text_refuses_a_slot_without_its_pair_and_a_link(self):
        make_save(self.longshot)
        (self.longshot / "slot_03" / "caption.sav").unlink()
        code, _, err = self.run_main("to-text", "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("slot_03 has no caption.sav", err)
        make_save(self.hookshot)
        os.symlink(self.tmp, self.hookshot / "slot_09")
        code, _, err = self.run_main("to-text", "hookshot", "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("is a link", err)

    def test_to_text_writes_nothing_on_a_dry_run(self):
        make_save(self.longshot)
        code, out, err = self.run_main("to-text", "--out", str(self.out), "--dry-run")
        self.assertEqual(code, 0, err)
        self.assertFalse(self.out.exists())
        self.assertIn("Dry run", out)
        self.assertIn("slot_00", out)

    def test_to_text_waits_for_nx2navi_to_commit(self):
        make_save(self.nx2navi)
        tx = self.nx2navi.parent.parent / "save-tx" / "ready-1"
        tx.mkdir(parents=True)
        (tx / "progress.sav").write_bytes(b"x")
        code, _, err = self.run_main("to-text", "nx2navi", "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("NX2navi still has a save waiting", err)
        self.assertEqual(self.run_main("to-text", "nx2navi", "--out", str(self.out), "--force")[0], 0)

    # -- from-text
    def text_of(self, folder, *args):
        make_save(folder)
        self.to_text(*args)

    def test_from_text_into_longshot_makes_the_same_save(self):
        self.text_of(self.hookshot, "hookshot", "--keep-date", "--settings")
        self.assertFalse(self.longshot.exists())
        code, out, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 0, err)
        got = tree(self.longshot)
        self.assertEqual(sorted(got), ["account.sav", "option.sav", "slot_00/caption.sav", "slot_00/progress.sav",
                                       "slot_03/caption.sav", "slot_03/progress.sav"])
        self.assertEqual(got["slot_00/progress.sav"], made_progress())
        self.assertEqual(got["slot_03/progress.sav"], made_progress())
        self.assertEqual(got["account.sav"], made_account())
        self.assertEqual(got["option.sav"], made_options())
        self.assertEqual(got["slot_00/caption.sav"], made_caption(jpeg=oot.grey_jpeg(543, 306)))   # (the picture is a grey one)
        self.assertIn(str(self.longshot), out)

    def test_from_text_into_every_project(self):
        self.text_of(self.longshot, "--settings")
        for name, folder in (("hookshot", self.hookshot), ("relink", self.relink)):
            make_save(folder, slots=(5,), settings=False)
            code, out, err = self.run_main("from-text", str(self.out), name)
            self.assertEqual(code, 0, err)
            self.assertEqual(tree(folder)["slot_00/progress.sav"], made_progress())
            self.assertIn("slot_05", tree(folder).__repr__())     # (the slot the file does not have stays)
        make_save(self.nx2navi, slots=(5,), settings=False)
        code, out, err = self.run_main("from-text", str(self.out), "nx2navi")
        self.assertEqual(code, 0, err)
        self.assertEqual(tree(self.nx2navi)["slot_03/progress.sav"], made_progress())

    def test_from_text_replaces_the_slots_it_has_and_keeps_the_others(self):
        make_save(self.longshot, slots=(0, 1))
        old = tree(self.longshot)
        (self.longshot / "slot_00" / "progress.sav").write_bytes(made_progress(keys=[1]))
        self.text_of(self.hookshot, "hookshot")
        code, out, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 0, err)
        got = tree(self.longshot)
        self.assertEqual(got["slot_00/progress.sav"], made_progress())                # (replaced)
        self.assertEqual(got["slot_01/progress.sav"], old["slot_01/progress.sav"])    # (not in the file: kept)
        self.assertIn("slot_03/progress.sav", got)
        self.assertEqual(got["account.sav"], old["account.sav"])                      # (no settings in the file: kept)
        backup = next(self.backups.iterdir())
        self.assertTrue(backup.name.startswith("from-text-longshot-"))
        self.assertEqual(tree(backup)["slot_01/progress.sav"], old["slot_01/progress.sav"])

    def test_from_text_replace_all_and_settings(self):
        make_save(self.longshot, slots=(0, 1))
        self.text_of(self.hookshot, "hookshot", "--settings")
        (self.longshot / "option.sav").write_bytes(b"mine")
        self.assertEqual(self.run_main("from-text", str(self.out), "--replace-all", "--keep-settings")[0], 0)
        got = tree(self.longshot)
        self.assertEqual(sorted(k for k in got if k.endswith("progress.sav")), ["slot_00/progress.sav", "slot_03/progress.sav"])
        self.assertEqual(got["option.sav"], b"mine")                                  # (--keep-settings)

    def test_from_text_slot_choice(self):
        self.text_of(self.hookshot, "hookshot")
        self.assertEqual(self.run_main("from-text", str(self.out), "--slot", "3")[0], 0)
        self.assertEqual(sorted(k for k in tree(self.longshot) if k.endswith("progress.sav")), ["slot_03/progress.sav"])
        code, _, err = self.run_main("from-text", str(self.out), "--slot", "7")
        self.assertEqual(code, 1)
        self.assertIn("has no slot 7", err)

    def test_from_text_into_a_folder(self):
        self.text_of(self.hookshot, "hookshot")
        target = self.tmp / "elsewhere"
        make_save(target, slots=(8,))
        self.assertEqual(self.run_main("from-text", str(self.out), "--to", str(target))[0], 0)
        self.assertIn("slot_03/progress.sav", tree(target))

    def test_from_text_into_a_new_or_empty_folder_makes_the_files_there(self):
        self.text_of(self.hookshot, "hookshot", "--keep-date", "--settings")
        self.running.return_value = ["Longshot"]      # (no game has its save in a folder that is new or empty)
        for name in ("new", "empty"):
            target = self.tmp / name
            if name == "empty":
                target.mkdir()
            code, out, err = self.run_main("from-text", str(self.out), "--to", str(target))
            self.assertEqual(code, 0, err)
            self.assertEqual(sorted(tree(target)), ["account.sav", "option.sav", "slot_00/caption.sav", "slot_00/progress.sav",
                                                    "slot_03/caption.sav", "slot_03/progress.sav"])
            self.assertEqual(tree(target)["slot_03/progress.sav"], made_progress())
        self.assertFalse(self.longshot.exists())
        # (a folder with something else in it is not taken for a save folder)
        other = self.tmp / "other"
        other.mkdir()
        (other / "notes.txt").write_text("mine")
        code, _, err = self.run_main("from-text", str(self.out), "--to", str(other))
        self.assertEqual(code, 1)
        self.assertIn("no Ocarina of Time save under", err)

    def test_from_text_dry_run_changes_nothing_and_says_what_it_would_do(self):
        self.text_of(self.hookshot, "hookshot")
        make_save(self.longshot, slots=(0, 1))
        before = tree(self.longshot)
        code, out, err = self.run_main("from-text", str(self.out), "--dry-run")
        self.assertEqual(code, 0, err)
        self.assertEqual(tree(self.longshot), before)
        self.assertFalse(self.backups.exists())
        self.assertIn("Dry run: nothing was changed", out)
        self.assertIn("slot_00", out)
        self.assertIn("slot_03", out)
        self.assertIn("slot_01", out)       # (kept)

    def test_from_text_refuses_another_game_version(self):
        make_save(self.hookshot, revision=REV + 1)
        self.to_text("hookshot")
        code, _, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("another game version", err)
        self.assertIn("--other-version", err)
        self.assertFalse(self.longshot.exists())
        self.assertEqual(self.run_main("from-text", str(self.out), "--other-version")[0], 0)
        self.assertEqual(struct.unpack_from("<I", (self.longshot / "slot_00" / "progress.sav").read_bytes(), 4)[0], REV + 1)

    def test_from_text_refuses_what_the_target_holds_of_another_game_version(self):
        self.text_of(self.hookshot, "hookshot")
        make_save(self.longshot, slots=(1,), revision=REV + 1)
        before = tree(self.longshot)
        code, _, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("target", err)
        self.assertIn("another game version", err)
        self.assertEqual(tree(self.longshot), before)
        self.assertEqual(self.run_main("from-text", str(self.out), "--other-version")[0], 0)

    def test_from_text_refuses_a_broken_document_and_changes_nothing(self):
        self.text_of(self.hookshot, "hookshot")
        doc = json.loads(self.out.read_text())
        doc["slots"][1]["progress"]["flags"]["Int"][0][1] = 2 ** 40
        self.out.write_text(json.dumps(doc))
        make_save(self.longshot, slots=(0,))
        before = tree(self.longshot)
        code, _, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("slot 3", err)
        self.assertEqual(tree(self.longshot), before)
        self.assertFalse(self.backups.exists())

    def test_check_text_and_from_text_refuse_a_document_that_would_make_a_file_nothing_can_read(self):
        jpeg = oot.grey_jpeg(4000, 4000)
        bad = [("a table marker as a flag", lambda d: d["slots"][0]["progress"]["flags"]["Bool"].append(["00000000", True])),
               ("a flag with the hash of a kind of file", lambda d: d["slots"][1]["progress"]["flags"]["Int"].append(["a3db7114", 5])),
               ("a table marker in a caption", lambda d: d["slots"][0]["caption"]["flags"]["Bool"].append(["00000000", True])),
               ("an empty raw value", lambda d: d["slots"][0]["progress"]["flags"]["String64"].append(["0badf00d", {"raw": ""}])),
               ("raw bytes that cannot be read back",
                lambda d: d["slots"][1]["caption"]["flags"]["Binary"].append(["0badf00d", {"raw": (u32(len(jpeg)) + jpeg).hex()}]))]
        self.text_of(self.hookshot, "hookshot")
        good = json.loads(self.out.read_text())
        make_save(self.longshot, slots=(0,))
        before = tree(self.longshot)
        for why, mutate in bad:
            with self.subTest(why):
                doc = copy.deepcopy(good)
                mutate(doc)
                self.out.write_text(json.dumps(doc))
                code, out, err = self.run_main("check-text", str(self.out))
                self.assertEqual(code, 1, out)
                self.assertIn("slot", err)
                code, out, err = self.run_main("from-text", str(self.out))
                self.assertEqual(code, 1, out)
                self.assertEqual(tree(self.longshot), before)
                self.assertFalse(self.backups.exists())

    def test_from_text_refuses_while_a_game_runs_and_a_waiting_nx2navi_commit(self):
        self.text_of(self.hookshot, "hookshot")
        self.running.return_value = ["Longshot"]
        code, _, err = self.run_main("from-text", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("close Longshot first", err)
        self.assertEqual(self.run_main("from-text", str(self.out), "--dry-run")[0], 0)
        self.running.return_value = []
        make_save(self.nx2navi)
        tx = self.nx2navi.parent.parent / "save-tx" / "ready-1"
        tx.mkdir(parents=True)
        (tx / "x").write_bytes(b"x")
        code, _, err = self.run_main("from-text", str(self.out), "nx2navi")
        self.assertEqual(code, 1)
        self.assertIn("NX2navi still has a save waiting", err)

    def test_from_text_into_a_program_that_has_no_save_yet(self):
        self.text_of(self.hookshot, "hookshot")
        code, _, err = self.run_main("from-text", str(self.out), "orchid")
        self.assertEqual(code, 1)
        self.assertIn("no Orchid save found", err)
        code, _, err = self.run_main("from-text", str(self.out), "nx2navi")
        self.assertEqual(code, 1)
        self.assertIn("no NX2navi save found", err)
        # (Longshot, Hookshot and ReLink get theirs made: the user id is theirs)
        shutil.rmtree(self.hookshot)
        for name, folder in (("relink", self.relink), ("hookshot", self.hookshot)):
            self.assertEqual(self.run_main("from-text", str(self.out), name)[0], 0)
            self.assertIn("slot_00/progress.sav", tree(folder))

    def test_from_text_a_file_that_is_not_there_or_not_text(self):
        code, _, err = self.run_main("from-text", str(self.tmp / "nothing.json"))
        self.assertEqual(code, 1)
        self.assertIn("nothing.json", err)
        junk = self.tmp / "junk.json"
        junk.write_bytes(b"\x00\x01")
        code, _, err = self.run_main("from-text", str(junk))
        self.assertEqual(code, 1)
        self.assertIn("not JSON", err)

    # -- the round trips the format is for
    def test_a_save_goes_through_the_text_and_comes_back_equal(self):
        make_save(self.hookshot)
        self.to_text("hookshot", "--settings")
        make_save(self.relink, slots=(7,), settings=False)
        self.assertEqual(self.run_main("from-text", str(self.out), "relink", "--replace-all")[0], 0)
        a, b = tree(self.hookshot), tree(self.relink)
        self.assertEqual(sorted(a), sorted(b))
        for k in a:
            if k.endswith("progress.sav") or k in ("account.sav", "option.sav"):
                self.assertEqual(a[k], b[k], k)                  # (byte for byte)

    def test_check_text(self):
        make_save(self.hookshot)
        self.to_text("hookshot")
        code, out, err = self.run_main("check-text", str(self.out))
        self.assertEqual(code, 0, err)
        self.assertIn("oot-save-text 1", out)
        self.assertIn("slot 0", out)
        self.assertIn("flag list revision %d" % REV, out)
        self.assertIn("game version 1.1.1", out)
        self.assertIn("source: hookshot", out)
        doc = json.loads(self.out.read_text())
        doc["slots"][0]["summary"]["rupees"] = 1
        self.out.write_text(json.dumps(doc))
        code, out, err = self.run_main("check-text", str(self.out))
        self.assertEqual(code, 0)
        self.assertIn("rupees", out)                             # (told, not refused: the flags are what count)
        doc["format"] = "x"
        self.out.write_text(json.dumps(doc))
        self.assertEqual(self.run_main("check-text", str(self.out))[0], 1)
        # a game version it does not know
        doc["format"] = "oot-save-text"
        doc["game"]["flag_list_revision"] = REV + 5
        self.out.write_text(json.dumps(doc))
        code, _, err = self.run_main("check-text", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("another game version", err)
        self.assertEqual(self.run_main("check-text", str(self.out), "--other-version")[0], 0)

    # -- NX2navi's share zip
    def nx2navi_zip(self, name="share.zip", manifest=None, members=None, attrs=None):
        """A zip as NX2navi's export writes it: manifest.json and save/... (the made-up save of make_save by default)."""
        folder = self.tmp / "zip-src"
        if not folder.exists():
            make_save(folder, slots=(1, 4))
        manifest = {"format": "nx2navi-save", "format_version": 1, "game": "The Legend of Zelda: Ocarina of Time",
                    "title_id": "0400486024dec000", "game_version": "1.1.1", "nx2navi": "0.9.9", "exported": "2026-11-12T10:00:00Z",
                    "exported_by": "launcher", "files": 6, "bug_report": False} if manifest is None else manifest
        path = self.tmp / name
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
            if manifest is not False:
                z.writestr("manifest.json", manifest if isinstance(manifest, str) else json.dumps(manifest, indent=1) + "\n")
            for p in sorted(folder.rglob("*")) if members is None else ():
                if p.is_file():
                    z.write(p, "save/" + p.relative_to(folder).as_posix())
            for member, data in (members or {}).items():
                info = zipfile.ZipInfo(member)
                info.external_attr = (attrs or {}).get(member, 0o644 << 16)
                z.writestr(info, data)
        return path

    def test_to_text_reads_an_nx2navi_zip(self):
        zip_path = self.nx2navi_zip()
        out = self.to_text("--from-zip", str(zip_path))
        doc = json.loads(self.out.read_text())
        self.assertEqual([s["slot"] for s in doc["slots"]], [1, 4])
        self.assertEqual(doc["provenance"]["source_project"], "nx2navi")
        self.assertEqual(doc["provenance"]["source_project_version"], "0.9.9")
        self.assertIn(str(zip_path), out)
        self.assertNotIn("oot-nx2navi-zip", out)                         # (not the folder it was unpacked into)
        self.assertNotIn("account", doc)
        self.assertEqual(self.run_main("to-text", "--from-zip", str(zip_path), "--out", str(self.tmp / "s.json"), "--settings")[0], 0)
        self.assertIn("account", json.loads((self.tmp / "s.json").read_text()))

    def test_a_text_file_makes_an_nx2navi_zip(self):
        make_save(self.hookshot)
        self.to_text("hookshot", "--keep-date", "--settings")
        zip_path = self.tmp / "for-nx2navi.zip"
        code, out, err = self.run_main("from-text", str(self.out), "--to-zip", str(zip_path))
        self.assertEqual(code, 0, err)
        with zipfile.ZipFile(zip_path) as z:
            self.assertIsNone(z.testzip())
            names = z.namelist()
            manifest = json.loads(z.read("manifest.json"))
            self.assertEqual(sorted(names), ["manifest.json", "save/account.sav", "save/option.sav", "save/slot_00/caption.sav",
                                             "save/slot_00/progress.sav", "save/slot_03/caption.sav", "save/slot_03/progress.sav"])
            self.assertEqual(z.read("save/slot_03/progress.sav"), made_progress())
            self.assertEqual(z.read("save/slot_03/caption.sav"), made_caption(jpeg=oot.grey_jpeg(543, 306)))
            self.assertTrue(all(i.date_time == (2026, 1, 1, 0, 0, 0) for i in z.infolist()))     # (no time of ours in it)
        self.assertEqual((manifest["format"], manifest["format_version"], manifest["title_id"], manifest["game_version"]),
                         ("nx2navi-save", 1, "0400486024dec000", "1.1.1"))
        self.assertEqual((manifest["files"], manifest["bug_report"], manifest["exported_by"]), (6, False, "longshot_saves.py"))
        self.assertNotIn("exported", manifest)
        # (and what NX2navi's import reads, this tool reads: back to the same text)
        again = self.tmp / "again.json"
        self.assertEqual(self.run_main("to-text", "--from-zip", str(zip_path), "--out", str(again), "--keep-date", "--settings")[0], 0)
        a, b = json.loads(self.out.read_text()), json.loads(again.read_text())
        for key in ("game", "names", "slots", "account", "options"):
            self.assertEqual(a[key], b[key], key)

    def test_zip_commands_refuse(self):
        make_save(self.hookshot)
        self.to_text("hookshot")
        z = self.tmp / "x.zip"
        for args in ((str(self.out), "hookshot", "--to-zip", str(z)), (str(self.out), "--to", str(self.tmp), "--to-zip", str(z)),
                     (str(self.out), "--replace-all", "--to-zip", str(z))):
            code, _, err = self.run_main("from-text", *args)
            self.assertEqual(code, 1)
            self.assertIn("takes no name", err)
        self.assertEqual(self.run_main("from-text", str(self.out), "--to-zip", str(z), "--dry-run")[0], 0)
        self.assertFalse(z.exists())
        self.assertEqual(self.run_main("from-text", str(self.out), "--to-zip", str(z))[0], 0)
        code, _, err = self.run_main("from-text", str(self.out), "--to-zip", str(z))
        self.assertEqual(code, 1)
        self.assertIn("already exists", err)
        self.assertEqual(self.run_main("from-text", str(self.out), "--to-zip", str(z), "--overwrite")[0], 0)
        self.assertFalse((self.tmp / "x.zip.part").exists())
        code, _, err = self.run_main("to-text", "hookshot", "--from-zip", str(z), "--out", str(self.tmp / "q.json"))
        self.assertEqual(code, 1)
        self.assertIn("takes no name", err)

    def test_an_nx2navi_zip_is_checked_as_nx2navi_checks_it(self):
        good = {"format": "nx2navi-save", "format_version": 1, "title_id": "0400486024dec000"}
        save = {"save/slot_00/progress.sav": made_progress(), "save/slot_00/caption.sav": made_caption()}

        def refused(why, **kw):
            path = self.nx2navi_zip(name="bad-%d.zip" % len(list(self.tmp.glob("bad-*"))), **kw)
            code, _, err = self.run_main("to-text", "--from-zip", str(path), "--out", str(self.tmp / "o.json"), "--overwrite")
            self.assertEqual(code, 1, why)
            self.assertIn(why, err)
            self.assertFalse((self.tmp / "o.json").exists())

        refused("no manifest.json", manifest=False, members=save)
        refused("cannot be read", manifest="not json", members=save)
        refused("not an NX2navi save manifest", manifest=dict(good, format="other"), members=save)
        refused("no format version", manifest={"format": "nx2navi-save", "title_id": "0400486024dec000"}, members=save)
        refused("newer NX2navi", manifest=dict(good, format_version=2), members=save)
        refused("another game", manifest=dict(good, title_id="0100000000010000", game="Another Game"), members=save)
        refused("outside the save", manifest=good, members=dict(save, **{"save/../evil.sav": b"x"}))
        refused("outside the save", manifest=good, members=dict(save, **{"save/a\\b.sav": b"x"}))
        refused("outside the save", manifest=good, members=dict(save, **{"save//x.sav": b"x"}))
        refused("holds a link", manifest=good, members=dict(save, **{"save/slot_01": b"/etc"}),
                attrs={"save/slot_01": 0o120777 << 16})
        refused("holds no save of this game", manifest=good, members={"save/notes.txt": b"x"})
        refused("more than a save", manifest=good, members=dict(save, **{"save/f%d" % i: b"" for i in range(4001)}))
        # (a bug report's own files and key files are not part of the save)
        path = self.nx2navi_zip(name="ok.zip", manifest=good, members=dict(save, **{"bug-report/nx2navi.log": b"log",
                                                                                      "save/title.keys": b"secret"}))
        self.assertEqual(self.run_main("to-text", "--from-zip", str(path), "--out", str(self.out))[0], 0)
        self.assertNotIn("secret", self.out.read_text())

    def test_a_damaged_nx2navi_zip_is_refused(self):
        path = self.nx2navi_zip()
        data = bytearray(path.read_bytes())
        info = zipfile.ZipFile(path).getinfo("save/slot_01/progress.sav")
        data[info.header_offset + 30 + len(info.filename) + 40] ^= 0xFF      # (a byte in the member's data)
        path.write_bytes(bytes(data))
        code, _, err = self.run_main("to-text", "--from-zip", str(path), "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertTrue("damaged" in err or "cannot be read" in err, err)
        junk = self.tmp / "junk.zip"
        junk.write_bytes(b"PK not a zip")
        code, _, err = self.run_main("to-text", "--from-zip", str(junk), "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("cannot be read as a zip file", err)
        code, _, err = self.run_main("to-text", "--from-zip", str(self.tmp / "none.zip"), "--out", str(self.out))
        self.assertEqual(code, 1)
        self.assertIn("no file at", err)

    # -- ReLink next to the others
    def test_relink_is_a_program_like_the_others(self):
        make_save(self.longshot, slots=(0,))
        # (ReLink has no save yet: it gets one made, as Hookshot does, with the same user id)
        self.assertEqual(self.run_main("export", "relink", "--backup-dir", str(self.backups))[0], 0)
        self.assertEqual(tree(self.relink)["slot_00/progress.sav"], made_progress())
        shutil.rmtree(self.longshot)
        self.assertEqual(self.run_main("import", "relink", "--backup-dir", str(self.backups))[0], 0)
        self.assertIn("slot_00/progress.sav", tree(self.longshot))
        self.assertIn(oot.RELINK, oot.OTHERS)
        self.assertEqual(oot.new_save_folder(oot.RELINK, None), str(self.data / "relink" / "save" / UID))
        self.assertIn("relink", oot.process_names())


if __name__ == "__main__":
    unittest.main()
