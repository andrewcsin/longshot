"""The text form of an Ocarina of Time save (the Switch 2 remake's): every flag of the game's save files as JSON, nothing of
the game, the files made again from it. docs/user/save-text.md is the format; this is its reader and writer, and the layer under
the `to-text`, `from-text` and `check-text` commands of scripts/longshot_saves.py. Standard library only.

A save file is read with oot_savefile.SaveFile (its header, its table, its key run: no game files are needed) and then
every entry of the table is taken as it is, by the group it sits in (the game's 32 types, in the table's fixed order):

  - a flag whose value is in the table's word (Bool, Int, Float, Enum, UInt) as a JSON value;
  - a flag whose value is in the data section (arrays, vectors, strings, 64-bit numbers, binary) as a JSON value too, when
    the bytes are exactly what writing that value would make; any other bytes as {"raw": hex}, so a file this tool does
    not understand still comes back byte for byte (never guessed at);
  - the key run (the Bool64bitKey flags that are true) as a sorted list of 64-bit keys;
  - the picture of caption.sav (the game's rendering of the screen) is NOT kept: it comes back as the scrubber's grey one.

The table's order and the data section's order are the file's own (the game's, not sorted by hash), so a file read and
written is byte for byte what it was. What is made again, and was not kept, is in docs/user/save-text.md ("Round trips").
"""
import base64
import binascii
import json
import math
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oot_savefile as osf  # noqa: E402

Fail = osf.Fail

FORMAT = "oot-save-text"
FORMAT_VERSION = 1
CONVERTER = "longshot_saves.py"
CONVERTER_VERSION = "1"
TITLE = "0400486024DEC000"
MAX_TEXT = 128 << 20          # (a file of all twelve slots is about 7 MB: anything above this is not one)
MAX_SLOT = 999                # (slot_00 to slot_11 exist; the script's SLOT takes two or three digits)
MAX_PICTURE = 2048            # (the game's file-select picture is 543x306: as the scrubber, larger is refused)

# The game versions this tool knows, by the flag list revision every save file carries at offset 4 (GameDataList.Product.110's:
# 2,982,123, the build NX2navi's launcher names 1.1.1, ReLink's README names e0f3ccfa and Hookshot's tests name 1.1.1 / e0f3ccfa).
KNOWN_REVISIONS = {2982123: {"version": "1.1.1", "build": "e0f3ccfa"}}

# The last entry of a table is the file's own SaveTypeHash (a value of 0, except progress.sav's: the offset of its key run).
ROLES = {"progress": 0xA3DB7114, "caption": 0x26F3523B, "account": 0xBE9F04BD, "options": 0xA60BA395}
FILE_NAMES = {"progress": "progress.sav", "caption": "caption.sav", "account": "account.sav", "options": "option.sav"}
# The hashes the table keeps for its own entries: 0 closes a group, a kind of file's hash is its last entry (and where a reader
# of the table stops, as oot_savefile does at progress.sav's). A flag with one of them is not a table that can be read.
RESERVED = (0,) + tuple(ROLES.values())

# The table's 32 groups, in order: group k is closed by an entry {0, k}. The names are the game's flag types; the groups
# 9, 10, 12, 13, 14, 16, 27 and 29 to 32 have no entry in any file seen, so nothing is assumed of them: raw bytes.
TYPE_NAMES = {1: "Bool", 2: "BoolArray", 3: "Int", 4: "IntArray", 5: "Float", 6: "FloatArray", 7: "Enum", 8: "EnumArray",
              11: "Vector3", 15: "String32", 17: "String64", 18: "String64Array", 19: "Binary", 20: "BinaryArray",
              21: "UInt", 22: "UIntArray", 23: "Int64", 24: "Int64Array", 25: "UInt64", 26: "UInt64Array",
              28: "WString16Array"}
for _g in range(1, 33):
    TYPE_NAMES.setdefault(_g, "Group%02d" % _g)
TYPE_GROUP = {name: g for g, name in TYPE_NAMES.items()}
INLINE = ("Bool", "Int", "Float", "Enum", "UInt")   # (the value is the table's word)

# The flags the plain fields are read from, and the date the scrubber sets (names as the save editor has them). Names of
# flags are the hash's preimage: a name is right when its hash is the flag's.
SUMMARY_NAMES = ("PlayerStatus.MaxLife", "PlayerStatus.Life", "PlayerStatus.CurrentRupee", "Sequence_CurrentBanc",
                 "Sequence_IsChildhood", "PlayerStatus.SavePos", "IsGameClear", "CaptionData.LocationName")
DATE_FIELDS = ("Year", "Month", "Day", "Hour", "Minute", "Second")
DATE_NAMES = tuple("CaptionData.Date." + f for f in DATE_FIELDS)
SCRUB_DATE = (2026, 1, 1, 0, 0, 0)
CLOCK = 0xEF10B80F            # (a UInt64 whose name is not known: the world's day in the high 32 bits, its second in the low)

HEX = {8: re.compile(r"[0-9a-fA-F]{8}\Z"), 16: re.compile(r"[0-9a-fA-F]{16}\Z")}


class Pictures:
    """What the codec needs of the JPEG code of longshot_saves.py (which this module does not import): size(jpeg) -> (width,
    height), grey(width, height) -> bytes of a mid-grey JPEG."""

    def __init__(self, size, grey):
        self.size, self.grey = size, grey


class _NoGame:
    """oot_savefile.SaveFile wants a game's flag list for the types of flags: the group a flag sits in says it here."""
    flags = {}
    revision = None


def hex8(h):
    return "%08x" % h


def hex16(k):
    return "%016x" % k


def _hash(value, what="a flag's hash"):
    if not isinstance(value, str) or not HEX[8].match(value):
        raise Fail("%s must be 8 hexadecimal digits, not %r" % (what, value))
    return int(value, 16)


def _key(value):
    if not isinstance(value, str) or not HEX[16].match(value):
        raise Fail("a key must be 16 hexadecimal digits, not %r" % (value,))
    return int(value, 16)


# ------------------------------------------------------------------------------------------------------ values
def _f32_json(bits):
    """The shortest decimal that is the same 32-bit float, as a JSON number; {"f32": bits} for NaN and infinities."""
    v = struct.unpack("<f", struct.pack("<I", bits))[0]
    if math.isnan(v) or math.isinf(v):
        return {"f32": hex8(bits)}
    for digits in range(1, 10):
        text = "%.*g" % (digits, v)
        if struct.unpack("<I", struct.pack("<f", float(text)))[0] == bits:
            return float(text)
    return v


def _f32_bits(value):
    if isinstance(value, dict):
        if set(value) != {"f32"}:
            raise Fail("a float is a number or {\"f32\": 8 hexadecimal digits}, not %r" % (value,))
        return _hash(value["f32"], "a float's bits")
    if type(value) not in (int, float):
        raise Fail("a float is a number, not %r" % (value,))
    try:
        number = float(value)
        if math.isnan(number) or math.isinf(number):
            raise OverflowError
        return struct.unpack("<I", struct.pack("<f", number))[0]
    except (OverflowError, ValueError):
        raise Fail("%r is not a 32-bit float" % (value,)) from None


def _int(value, low, high, what):
    if type(value) is not int or not low <= value <= high:
        raise Fail("%s is a whole number from %d to %d, not %r" % (what, low, high, value))
    return value


def _int64(value, signed):
    low, high = (-(1 << 63), (1 << 63) - 1) if signed else (0, (1 << 64) - 1)
    if not isinstance(value, str) or not re.match(r"-?[0-9]{1,20}\Z", value) or not low <= int(value) <= high:
        raise Fail("a %s 64-bit number is text (\"123\") from %d to %d, not %r" % ("signed" if signed else "unsigned", low, high, value))
    return int(value)


def _string(value, size, wide=False):
    """The bytes of a string of `size` bytes: text, its end (a NUL) and zeros; or {"string", "residue"} when the game left
    what was in the buffer before after the end (it does not clear it): the residue is hexadecimal and goes after the end."""
    residue = b""
    if isinstance(value, dict):
        if set(value) != {"string", "residue"} or not isinstance(value["string"], str) or not isinstance(value["residue"], str):
            raise Fail("a string with a residue is {\"string\": text, \"residue\": hexadecimal}, not %r" % (value,))
        try:
            residue = bytes.fromhex(value["residue"])
        except ValueError:
            raise Fail("a string's residue is hexadecimal digits in pairs, not %r" % value["residue"][:40]) from None
        value = value["string"]
    if not isinstance(value, str):
        raise Fail("a string is text, not %r" % (value,))
    raw = value.encode("utf-16-le" if wide else "utf-8", "surrogatepass")
    end = 2 if wide else 1
    if len(raw) + end + len(residue) > size or "\0" in value or len(residue) % end:
        raise Fail("%r does not fit %d bytes with its end (and holds no NUL)" % (value, size))
    return (raw + bytes(end) + residue).ljust(size, b"\0")


def _unstring(raw, wide=False):
    """A string of fixed size, as _string makes it: text, or {"string", "residue"}. ValueError when it has no end."""
    end = 2 if wide else 1
    at = 0
    while at + end <= len(raw) and raw[at:at + end] != bytes(end):
        at += end
    if at + end > len(raw):
        raise ValueError("no end")
    text = raw[:at].decode("utf-16-le" if wide else "utf-8")
    residue = raw[at + end:].rstrip(b"\0")
    if len(residue) % end:
        residue += bytes(1)
    return {"string": text, "residue": residue.hex()} if residue else text


def _binary(value):
    if not isinstance(value, dict) or set(value) != {"base64"} or not isinstance(value["base64"], str):
        raise Fail("binary data is {\"base64\": text}, not %r" % (value,))
    try:
        return base64.b64decode(value["base64"].encode("ascii"), validate=True)
    except (binascii.Error, UnicodeEncodeError):
        raise Fail("binary data is not base64: %r" % value["base64"][:40]) from None


def _array(value, encode):
    if not isinstance(value, list):
        raise Fail("an array is a list, not %r" % (value,))
    return struct.pack("<I", len(value)) + b"".join(encode(v) for v in value)


def _bool_array(value):
    if not isinstance(value, list) or any(type(v) is not bool for v in value):
        raise Fail("a bool array is a list of true and false, not %r" % (value,))
    words = [0] * -(-len(value) // 32)
    for i, bit in enumerate(value):
        words[i // 32] |= int(bit) << (i % 32)
    return struct.pack("<I%dI" % len(words), len(value), *words)


def encode_span(t, value):
    """The bytes a flag of type t holds in the data section, for its JSON value. Fail when it is not a value of that type."""
    if isinstance(value, dict) and set(value) == {"raw"}:
        try:
            raw = bytes.fromhex(value["raw"]) if isinstance(value["raw"], str) else _bad(value)
        except ValueError:
            raise Fail("raw bytes are hexadecimal digits in pairs, not %r" % value["raw"][:40]) from None
        if not raw:
            raise Fail("a raw value is empty: every value in the data section has bytes, and an empty one would give the next the same offset")
        return raw
    if t.startswith("Group"):
        raise Fail("a %s flag holds raw bytes ({\"raw\": hex}): nothing else is known of it" % t)
    if t == "BoolArray":
        return _bool_array(value)
    if t == "IntArray":
        return _array(value, lambda v: struct.pack("<i", _int(v, -(1 << 31), (1 << 31) - 1, "an Int")))
    if t == "UIntArray":
        return _array(value, lambda v: struct.pack("<I", _int(v, 0, (1 << 32) - 1, "a UInt")))
    if t == "FloatArray":
        return _array(value, lambda v: struct.pack("<I", _f32_bits(v)))
    if t == "EnumArray":
        return _array(value, lambda v: struct.pack("<I", _hash(v, "an enum value")))
    if t == "Vector3":
        if not isinstance(value, list) or len(value) != 3:
            raise Fail("a Vector3 is a list of three numbers, not %r" % (value,))
        return b"".join(struct.pack("<I", _f32_bits(v)) for v in value)
    if t == "String32":
        return _string(value, 32)
    if t == "String64":
        return _string(value, 64)
    if t == "String64Array":
        return _array(value, lambda v: _string(v, 64))
    if t == "WString16Array":
        return _array(value, lambda v: _string(v, 32, wide=True))
    if t == "Binary":
        data = _binary(value)
        return struct.pack("<I", len(data)) + data
    if t == "BinaryArray":
        return _array(value, lambda v: struct.pack("<I", len(_binary(v))) + _binary(v))
    if t == "Int64":
        return struct.pack("<q", _int64(value, True))
    if t == "UInt64":
        return struct.pack("<Q", _int64(value, False))
    if t == "Int64Array":
        return _array(value, lambda v: struct.pack("<q", _int64(v, True)))
    if t == "UInt64Array":
        return _array(value, lambda v: struct.pack("<Q", _int64(v, False)))
    raise Fail("%s is not a type of flag with its value in the data section" % t)


def _bad(value):
    raise Fail("raw bytes are hexadecimal digits in pairs, not %r" % (value,))


def _counted(span, size):
    n = struct.unpack_from("<I", span, 0)[0]
    if len(span) != 4 + n * size:
        raise ValueError("count")
    return n, span[4:]


def decode_span(t, span):
    """The JSON value of the bytes of a flag of type t in the data section. ValueError when they are not laid out as
    that type is (the caller keeps them raw)."""
    if len(span) < 4 and t not in ("Vector3", "String32", "String64", "Int64", "UInt64"):
        raise ValueError("short")
    if t == "BoolArray":
        n = struct.unpack_from("<I", span, 0)[0]
        words = -(-n // 32)
        if len(span) != 4 + 4 * words:
            raise ValueError("count")
        w = struct.unpack_from("<%dI" % words, span, 4)
        return [bool(w[i // 32] >> (i % 32) & 1) for i in range(n)]
    if t in ("IntArray", "UIntArray", "FloatArray", "EnumArray"):
        n, body = _counted(span, 4)
        w = struct.unpack("<%d%s" % (n, "i" if t == "IntArray" else "I"), body)
        return list(w) if t in ("IntArray", "UIntArray") else [_f32_json(v) if t == "FloatArray" else hex8(v) for v in w]
    if t == "Vector3":
        if len(span) != 12:
            raise ValueError("size")
        return [_f32_json(v) for v in struct.unpack("<3I", span)]
    if t in ("String32", "String64"):
        if len(span) != (32 if t == "String32" else 64):
            raise ValueError("size")
        return _unstring(span)
    if t == "String64Array":
        n, body = _counted(span, 64)
        return [_unstring(body[i * 64:(i + 1) * 64]) for i in range(n)]
    if t == "WString16Array":
        n, body = _counted(span, 32)
        return [_unstring(body[i * 32:(i + 1) * 32], wide=True) for i in range(n)]
    if t == "Binary":
        n, body = _counted(span, 1)
        return {"base64": base64.b64encode(body).decode("ascii")}
    if t == "BinaryArray":
        n, at, out = struct.unpack_from("<I", span, 0)[0], 4, []
        for _ in range(n):
            size = struct.unpack_from("<I", span, at)[0]
            out.append({"base64": base64.b64encode(span[at + 4:at + 4 + size]).decode("ascii")})
            at += 4 + size
        if at != len(span):
            raise ValueError("size")
        return out
    if t in ("Int64", "UInt64"):
        if len(span) != 8:
            raise ValueError("size")
        return str(struct.unpack("<q" if t == "Int64" else "<Q", span)[0])
    if t in ("Int64Array", "UInt64Array"):
        n, body = _counted(span, 8)
        return [str(v) for v in struct.unpack("<%d%s" % (n, "q" if t == "Int64Array" else "Q"), body)]
    raise ValueError("type")


def decode_word(t, word):
    if t == "Bool":
        return bool(word) if word in (0, 1) else word
    if t == "Int":
        return struct.unpack("<i", struct.pack("<I", word))[0]
    if t == "UInt":
        return word
    if t == "Float":
        return _f32_json(word)
    return hex8(word)   # Enum


def encode_word(t, value):
    if t == "Bool":
        if value is True or value is False:
            return int(value)
        return _int(value, 0, (1 << 32) - 1, "a Bool")
    if t == "Int":
        return _int(value, -(1 << 31), (1 << 31) - 1, "an Int") & 0xFFFFFFFF
    if t == "UInt":
        return _int(value, 0, (1 << 32) - 1, "a UInt")
    if t == "Float":
        return _f32_bits(value)
    return _hash(value, "an enum value")   # Enum


# ------------------------------------------------------------------------------------------------- native files
def _table(sf, role, name):
    """((hash, word) by group number, the tail's hash and word) of the table of an oot_savefile.SaveFile, checked."""
    b, o, want, groups, cur, seen = sf.b, osf.TABLE, 1, {}, [], set()
    while want <= 32:
        if o + 8 > sf.start:
            raise Fail("%s: the table ends before group %d closes: not a table of this game's save files" % (name, want))
        h, w = struct.unpack_from("<II", b, o)
        o += 8
        if h == 0:
            if w != want:
                raise Fail("%s: group %d closes where %d was expected: not laid out as this tool knows" % (name, w, want))
            groups[want], cur, want = cur, [], want + 1
        else:
            if h in seen:
                raise Fail("%s: %08x is in the table twice" % (name, h))
            seen.add(h)
            cur.append((h, w))
    if o + 8 != sf.start:
        raise Fail("%s: the table ends at %d but the header says %d: not laid out as this tool knows" % (name, o + 8, sf.start))
    tail = struct.unpack_from("<II", b, o)
    if tail[0] != ROLES[role]:
        raise Fail("%s is not a %s save file (its table ends with %08x, not %08x)" % (name, role, tail[0], ROLES[role]))
    if role != "progress" and tail[1] != 0:
        raise Fail("%s: its table ends with a value of %d where %s has 0" % (name, tail[1], role))
    return groups, tail


def read_native(data, role, pictures, name=None):
    """(file, revision) of the bytes of a save file of the kind `role` (progress, caption, account or options): the text form of
    the file, and the flag list revision in its header. Fail when it is not laid out exactly as the game writes it."""
    name = name or FILE_NAMES[role]
    sf = osf.SaveFile(data, _NoGame(), name)
    groups, tail = _table(sf, role, name)
    b = sf.b
    data_end = sf.keys_at if role == "progress" else len(b)
    if role == "progress" and tail[1] != sf.keys_at:
        raise Fail("%s: the key table was not found where its table says" % name)
    spans, offsets = {}, []
    for g in range(1, 33):
        if TYPE_NAMES[g] not in INLINE:
            offsets += [(w, g, h) for h, w in groups[g]]
    if offsets and offsets[0][0] != sf.start:
        raise Fail("%s: the data section starts at %d, not where the table ends (%d)" % (name, offsets[0][0], sf.start))
    if not offsets and data_end != sf.start:
        raise Fail("%s: %d bytes of data that no flag points to" % (name, data_end - sf.start))
    for i, (off, g, h) in enumerate(offsets):
        nxt = offsets[i + 1][0] if i + 1 < len(offsets) else data_end
        if not off < nxt <= data_end:
            raise Fail("%s: the data section's values are not one after the other (%08x at %d, the next at %d)" % (name, h, off, nxt))
        spans[(g, h)] = bytes(b[off:nxt])
    flags = {}
    for g in range(1, 33):
        if not groups[g]:
            continue
        t, out = TYPE_NAMES[g], []
        for h, w in groups[g]:
            if t in INLINE:
                value = decode_word(t, w)
            else:
                span = spans[(g, h)]
                value = _picture(span, pictures, name) if role == "caption" and t == "Binary" else None
                if value is None:
                    try:
                        value = decode_span(t, span)
                        if encode_span(t, value) != span:
                            raise ValueError("not what writing it makes")
                    except (ValueError, struct.error, UnicodeDecodeError, Fail):
                        value = {"raw": span.hex()}
            out.append([hex8(h), value])
        flags[t] = out
    file = {"tail": hex8(tail[0])}
    extra = bytes(b[12:osf.TABLE])
    if any(extra):
        file["header_extra"] = extra.hex()
    file["flags"] = flags
    if role == "progress":
        file["keys"] = [hex16(k) for k in sf.keys]
    return file, sf.revision


def _picture(span, pictures, name):
    """{"picture": {...}} for the span of a caption's Binary flag that is the game's JPEG; None when it is not one."""
    if len(span) < 8 or struct.unpack_from("<I", span, 0)[0] != len(span) - 4:
        return None
    jpeg = span[4:]
    if jpeg[:2] != b"\xff\xd8" or jpeg[-2:] != b"\xff\xd9":
        return None
    try:
        width, height = pictures.size(jpeg)
    except Exception as e:   # (the JPEG code's own error type)
        raise Fail("%s: its picture is a JPEG this tool cannot read (%s): not kept, not guessed at" % (name, e)) from None
    if width > MAX_PICTURE or height > MAX_PICTURE:
        raise Fail("%s: its picture is %dx%d: larger than a file-select picture, refused" % (name, width, height))
    return {"picture": {"width": width, "height": height}}


def _grey(value, pictures, name):
    pic = value["picture"]
    if not isinstance(pic, dict) or set(pic) != {"width", "height"}:
        raise Fail("%s: a picture is {\"picture\": {\"width\": w, \"height\": h}}" % name)
    width, height = (_int(pic[k], 1, MAX_PICTURE, "a picture's " + k) for k in ("width", "height"))
    jpeg = pictures.grey(width, height)
    return struct.pack("<I", len(jpeg)) + jpeg


def build_native(file, role, revision, pictures, name=None):
    """The bytes of a save file of the kind `role`, from its text form and a flag list revision. Fail when the text is not a
    file of that kind. The key run is written sorted, as the game writes it; a picture is the scrubber's grey one."""
    name = name or FILE_NAMES[role]
    if not isinstance(file, dict):
        raise Fail("%s must be an object" % name)
    tail = _hash(file.get("tail"), "%s's tail" % name) if "tail" in file else _missing(name, "tail")
    if tail != ROLES[role]:
        raise Fail("%s is not a %s save file (its tail is %08x, not %08x)" % (name, role, tail, ROLES[role]))
    flags = file.get("flags") if isinstance(file.get("flags"), dict) else _missing(name, "flags")
    extra = file.get("header_extra", "00" * 28)
    try:
        extra = bytes.fromhex(extra)
    except (ValueError, TypeError):
        raise Fail("%s: header_extra is hexadecimal digits in pairs" % name) from None
    if len(extra) != osf.TABLE - 12:
        raise Fail("%s: header_extra is %d bytes, not %d" % (name, len(extra), osf.TABLE - 12))
    for t in flags:
        if t not in TYPE_GROUP:
            raise Fail("%s: %r is not a type of flag (%s)" % (name, t, ", ".join(TYPE_NAMES[g] for g in sorted(TYPE_NAMES))))
    seen, entries = set(), {}
    for t, items in flags.items():
        if not isinstance(items, list):
            raise Fail("%s: the %s flags are a list" % (name, t))
        for item in items:
            if not isinstance(item, list) or len(item) != 2:
                raise Fail("%s: a flag is [hash, value], not %r" % (name, item))
            h = _hash(item[0])
            if h in RESERVED:
                raise Fail("%s: %08x is a hash the table keeps for itself (a group's end, or a kind of file), not a flag's" % (name, h))
            if h in seen:
                raise Fail("%s: %08x is there twice" % (name, h))
            seen.add(h)
            try:
                if t in INLINE:
                    value = encode_word(t, item[1])
                elif role == "caption" and t == "Binary" and isinstance(item[1], dict) and set(item[1]) == {"picture"}:
                    value = _grey(item[1], pictures, name)
                else:
                    value = encode_span(t, item[1])
            except Fail as e:
                raise Fail("%s: flag %08x (%s): %s" % (name, h, t, e)) from None
            entries.setdefault(TYPE_GROUP[t], []).append((h, value))
    keys = None
    if role == "progress":
        listed = file.get("keys") if isinstance(file.get("keys"), list) else _missing(name, "keys")
        keys = sorted(_key(k) for k in listed)
        if len(set(keys)) != len(keys):
            raise Fail("%s: a key is there twice" % name)
    elif "keys" in file:
        raise Fail("%s: only progress.sav has keys" % name)
    start = osf.TABLE + 8 * (sum(len(v) for v in entries.values()) + 32 + 1)
    table, body = bytearray(), bytearray()
    for g in range(1, 33):
        for h, value in entries.get(g, ()):
            word = value
            if isinstance(value, bytes):
                word, body = start + len(body), body + value
            table += struct.pack("<II", h, word)
        table += struct.pack("<II", 0, g)
    table += struct.pack("<II", tail, start + len(body) if keys is not None else 0)
    out = struct.pack("<III", osf.MAGIC, revision, start) + extra + bytes(table) + bytes(body)
    if keys is not None:
        out += struct.pack("<%dQ" % (len(keys) + 1), *keys, 0)
    if len(out) > osf.MAX_FILE:
        raise Fail("%s would be %d bytes: larger than any save file" % (name, len(out)))
    try:
        read_native(out, role, pictures, name)      # (what is made has to be a file this tool reads: check-text and from-text rest on it)
    except Fail as e:
        raise Fail("this would not make a save file that can be read back: %s" % e) from None
    return out


def _missing(name, member):
    raise Fail("%s has no %s" % (name, member))


# ---------------------------------------------------------------------------------------------------- the summary
def _values(file):
    """{hash: (type, value)} of the flags of a file's text form."""
    return {int(h, 16): (t, v) for t, items in file["flags"].items() for h, v in items}


def _text(value):
    """The text of a decoded string (text, or {"string", "residue"}: the residue the game left after the end is not part of it);
    None for anything else, the bytes of a string with no end ({"raw": hex}) included: they are not text."""
    if isinstance(value, dict):
        value = value.get("string")
    return value if isinstance(value, str) else None


def summary(progress, caption):
    """The plain fields of a slot, read from the text forms of its progress.sav and caption.sav. Informational: the flags
    are what a document is; a field the flags do not have, or have only as raw bytes, is left out. No play time exists in the
    game's saves."""
    p, c, N = _values(progress), _values(caption), {n: osf.murmur3(n) for n in SUMMARY_NAMES + DATE_NAMES}

    def get(values, name, types):
        t, v = values.get(N[name] if name in N else name, (None, None))
        if t not in types:
            return None
        return _text(v) if t.startswith("String") else v

    out = {}
    scene = get(c, "CaptionData.LocationName", ("String64",))
    maps = [m for m in (_text(v) for h, (t, v) in c.items() if t == "String64" and h != N["CaptionData.LocationName"]) if m is not None]
    if scene is not None:
        out["place"] = {"scene": scene}
        if len(maps) == 1:
            out["place"]["map"] = maps[0]
    area = get(p, "Sequence_CurrentBanc", ("String64",))
    if area is not None:
        out["area"] = area
    child = get(p, "Sequence_IsChildhood", ("Bool",))
    if child in (True, False):
        out["age"] = "child" if child else "adult"
    top, now = get(p, "PlayerStatus.MaxLife", ("Int",)), get(p, "PlayerStatus.Life", ("Int",))
    if top is not None:
        out["hearts"] = {"max": top / 4}
        if now is not None:
            out["hearts"]["current"] = now / 4
    rupees = get(p, "PlayerStatus.CurrentRupee", ("Int",))
    if rupees is not None:
        out["rupees"] = rupees
    pos = get(p, "PlayerStatus.SavePos", ("Vector3",))
    if isinstance(pos, list) and all(type(x) in (int, float) for x in pos):
        out["position"] = pos
    clock = get(p, CLOCK, ("UInt64", "Int64"))
    if isinstance(clock, str):
        sec = int(clock) & 0xFFFFFFFF
        out["world_clock"] = {"day": int(clock) >> 32, "time": "%02d:%02d" % (sec // 3600, sec % 3600 // 60)}
    clear = get(p, "IsGameClear", ("Bool",))
    if clear in (True, False):
        out["cleared"] = clear
    date = [get(c, n, ("Int",)) for n in DATE_NAMES]
    if all(type(d) is int for d in date):
        out["saved"] = "%04d-%02d-%02d %02d:%02d:%02d" % tuple(date)
    return out


def _scrub_date(caption):
    """The six date flags of a caption's text form set to the scrubber's 2026-01-01 00:00:00."""
    dates = {hex8(osf.murmur3(n)): v for n, v in zip(DATE_NAMES, SCRUB_DATE)}
    for item in caption["flags"].get("Int", ()):
        if item[0] in dates:
            item[1] = dates[item[0]]


# --------------------------------------------------------------------------------------------------- a document
def _names_present(files, candidates):
    present = set()
    for file in files:
        for t, items in file["flags"].items():
            for h, v in items:
                present.add(h)
                if t == "Enum":
                    present.add(v)
                elif t == "EnumArray":
                    present.update(v)
    out = {}
    for name in candidates:
        h = hex8(osf.murmur3(name))
        if h in present:
            out[h] = name
    return dict(sorted(out.items()))


def make_document(slots, account, options, pictures, source_project=None, source_version=None, keep_date=False,
                  names=(), include_names=True):
    """The text form (a dict) of {slot number: (progress.sav bytes, caption.sav bytes)} and, when given, account.sav and
    option.sav bytes. The caption's date is the scrubber's (2026-01-01 00:00:00) unless keep_date; names are the ones this
    tool reads plus `names` (each kept only when its hash is a flag or an enum value of the save); no picture, no path,
    no user id, no file time goes in. Fail when a file is not one of the game's or two files differ in game version."""
    revisions, out_slots, files = {}, [], []
    for number in sorted(slots):
        if not isinstance(number, int) or not 0 <= number <= MAX_SLOT:
            raise Fail("slot number: 0 to %d" % MAX_SLOT)
        slot = {"slot": number}
        pair = []
        for role, data in zip(("progress", "caption"), slots[number]):
            label = "slot_%02d/%s" % (number, FILE_NAMES[role])
            file, revision = read_native(data, role, pictures, label)
            revisions.setdefault(revision, label)
            pair.append(file)
        if not keep_date:
            _scrub_date(pair[1])
        slot["summary"] = summary(*pair)
        slot["progress"], slot["caption"] = pair
        out_slots.append(slot)
        files += pair
    extra = {}
    for role, data in (("account", account), ("options", options)):
        if data is not None:
            extra[role], revision = read_native(data, role, pictures)
            revisions.setdefault(revision, FILE_NAMES[role])
            files.append(extra[role])
    if len(revisions) > 1:
        raise Fail("the files are of different game versions (flag list revisions %s)" %
                   ", ".join("%d in %s" % (r, n) for r, n in sorted(revisions.items())))
    revision = next(iter(revisions)) if revisions else _missing("the document", "a file")
    game = {"title_id": TITLE, "flag_list_revision": revision}
    game.update(KNOWN_REVISIONS.get(revision, {}))
    doc = {"format": FORMAT, "version": FORMAT_VERSION, "game": game,
           "provenance": {"source_project": source_project, "source_project_version": source_version,
                          "converter": CONVERTER, "converter_version": CONVERTER_VERSION,
                          "left_out": {"picture": True, "date": not keep_date, "settings": not extra,
                                       "names": not include_names}}}
    if include_names:
        known = _names_present(files, SUMMARY_NAMES + DATE_NAMES + tuple(names))
        if known:
            doc["names"] = known
    doc["slots"] = out_slots
    doc.update(extra)
    return doc


def loads(source):
    """The document in JSON text. Fail when it is not JSON, is too large, is not an object or repeats a member."""
    if len(source) > MAX_TEXT:
        raise Fail("the text is larger than the %d MB a save document can be" % (MAX_TEXT >> 20))

    def members(pairs):
        out = {}
        for k, v in pairs:
            if k in out:
                raise Fail("the member %r is there twice" % k)
            out[k] = v
        return out

    def constant(c):
        raise ValueError(c)

    try:
        doc = json.loads(source, object_pairs_hook=members, parse_constant=constant)
    except ValueError as e:
        raise Fail("this is not JSON (%s)" % e) from None
    except RecursionError:
        raise Fail("this is not JSON (nested too deep)") from None
    if not isinstance(doc, dict):
        raise Fail("a save document is an object, not %s" % ("a " + type(doc).__name__))
    return doc


def check_document(doc):
    """The flag list revision of a document, after checking what makes it a document of this format and game."""
    if doc.get("format") != FORMAT:
        raise Fail("this is not an %s file (its format is %r)" % (FORMAT, doc.get("format")))
    version = doc.get("version")
    if type(version) is not int or version < 1:
        raise Fail("its version is %r: a whole number from 1" % (version,))
    if version > FORMAT_VERSION:
        raise Fail("its format version %d is newer than this tool reads (%d): update the tool" % (version, FORMAT_VERSION))
    game = doc.get("game") if isinstance(doc.get("game"), dict) else _missing("the document", "game")
    if str(game.get("title_id", "")).upper() != TITLE:
        raise Fail("this is a save of another game (title id %r, not %s)" % (game.get("title_id"), TITLE))
    revision = game.get("flag_list_revision")
    if type(revision) is not int or not 0 < revision < 1 << 32:
        raise Fail("game.flag_list_revision is the number in the header of the save files: a whole number, not %r" % (revision,))
    slots = doc.get("slots")
    if not isinstance(slots, list):
        raise Fail("slots: a list of slots")
    if not slots:
        raise Fail("there are no slots in this document")
    seen = set()
    for slot in slots:
        if not isinstance(slot, dict):
            raise Fail("a slot is an object")
        number = slot.get("slot")
        if type(number) is not int or not 0 <= number <= MAX_SLOT:
            raise Fail("the slot number is a whole number from 0 to %d, not %r" % (MAX_SLOT, number))
        if number in seen:
            raise Fail("slot %d twice" % number)
        seen.add(number)
        for member in ("progress", "caption"):
            if not isinstance(slot.get(member), dict):
                raise Fail("slot %d has no %s" % (number, member))
        pictures = [v for t, items in slot["caption"].get("flags", {}).items() if t == "Binary" and isinstance(items, list)
                    for h, v in (i for i in items if isinstance(i, list) and len(i) == 2) if isinstance(v, dict) and "picture" in v]
        if len(pictures) != 1:
            raise Fail("slot %d's caption has %d pictures: it needs one (its Binary flag {\"picture\": ...}), as the Load screen shows it"
                       % (number, len(pictures)))
    return revision


class Files:
    """What a document makes: slots {number: (progress.sav, caption.sav)}, account and options (bytes or None) and the flag
    list revision every file's header has."""

    def __init__(self, slots, account, options, revision):
        self.slots, self.account, self.options, self.revision = slots, account, options, revision


def document_files(doc, pictures, other_version=False, only=None):
    """The save files a document makes (Files), for the slots in `only` (default: all). Fail when it is not a document of this
    format and game, when its game version is one this tool does not know (unless other_version), or when any file of it is
    not a file of its kind: nothing is made then."""
    revision = check_document(doc)
    if revision not in KNOWN_REVISIONS and not other_version:
        raise Fail("this document is of another game version (flag list revision %d; this tool knows %s): pass --other-version "
                   "to write it anyway" % (revision, ", ".join(str(r) for r in sorted(KNOWN_REVISIONS))))
    slots = {}
    for slot in doc["slots"]:
        n = slot["slot"]
        if only is not None and n not in only:
            continue
        try:
            slots[n] = tuple(build_native(slot[m], m, revision, pictures, "%s" % FILE_NAMES[m]) for m in ("progress", "caption"))
        except Fail as e:
            raise Fail("slot %d: %s" % (n, e)) from None
    extra = {}
    for role in ("account", "options"):
        if role in doc:
            try:
                extra[role] = build_native(doc[role], role, revision, pictures)
            except Fail as e:
                raise Fail("%s: %s" % (role, e)) from None
    return Files(slots, extra.get("account"), extra.get("options"), revision)


def document_problems(doc):
    """What a document says that its flags do not: a plain field that differs from what the flags give, a name that is not the
    flag's. Told, never refused: the flags are what a document is."""
    out = []
    for slot in doc["slots"]:
        try:
            now = summary(slot["progress"], slot["caption"])
        except (KeyError, TypeError, ValueError):
            continue
        for key, said in (slot.get("summary") or {}).items():
            if key in now and now[key] != said:
                out.append("slot %d: the summary's %s is %s; its flags say %s" % (slot["slot"], key, json.dumps(said), json.dumps(now[key])))
    for h, name in (doc.get("names") or {}).items():
        if not isinstance(name, str) or not isinstance(h, str) or not HEX[8].match(h) or osf.murmur3(name) != int(h, 16):
            out.append("the name %s is not the name of %s" % (json.dumps(name), h))
    return out


# ------------------------------------------------------------------------------------------------------- writing
def _inline(value):
    return json.dumps(value, ensure_ascii=True, separators=(", ", ": "))


def _pretty(value, indent):
    """JSON, a member to a line; lists on one line."""
    pad = " " * indent
    if isinstance(value, dict) and value:
        rows = ["%s %s: %s" % (pad, _inline(k), _pretty(v, indent + 1).lstrip()) for k, v in value.items()]
        return "{\n" + ",\n".join(rows) + "\n" + pad + "}"
    return _inline(value)


def _file(file, indent):
    pad = " " * indent
    rows = []
    for k, v in file.items():
        if k == "flags":
            groups = []
            for t, items in v.items():
                lines = ",\n".join("%s   %s" % (pad, _inline(item)) for item in items)
                groups.append("%s  %s: [%s]" % (pad, _inline(t), "\n" + lines + "\n" + pad + "  " if items else ""))
            rows.append("%s %s: {\n%s\n%s }" % (pad, _inline(k), ",\n".join(groups), pad) if groups else "%s %s: {}" % (pad, _inline(k)))
        elif k == "keys":
            chunks = [_inline(v[i:i + 4])[1:-1] for i in range(0, len(v), 4)]
            rows.append("%s %s: [%s]" % (pad, _inline(k), "\n" + ",\n".join("%s   %s" % (pad, c) for c in chunks) + "\n" + pad + " " if v else ""))
        else:
            rows.append("%s %s: %s" % (pad, _inline(k), _inline(v)))
    return "{\n" + ",\n".join(rows) + "\n" + pad + "}"


def dumps(doc):
    """The document as JSON text, the same text for the same document: a member to a line, a flag to a line, ASCII, a
    newline at the end."""
    rows = []
    for k, v in doc.items():
        if k == "slots":
            slots = []
            for slot in v:
                members = []
                for sk, sv in slot.items():
                    members.append("   %s: %s" % (_inline(sk), _file(sv, 3) if sk in ("progress", "caption") else _pretty(sv, 3).lstrip()))
                slots.append("  {\n" + ",\n".join(members) + "\n  }")
            rows.append(" %s: [\n%s\n ]" % (_inline(k), ",\n".join(slots)))
        elif k in ("account", "options"):
            rows.append(" %s: %s" % (_inline(k), _file(v, 1)))
        else:
            rows.append(" %s: %s" % (_inline(k), _pretty(v, 1).lstrip()))
    return "{\n" + ",\n".join(rows) + "\n}\n"
