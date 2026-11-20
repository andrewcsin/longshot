"""The game's save files and the game data that explains them, read and written without the game. Standard library only,
except for zstd: the game's data files are zstd frames, read with the `zstandard` package or Python 3.14's own
`compression.zstd`. This is the layer under scripts/longshot_save_editor.py (docs/dev/reference/save-editor.md); nothing of the game is in
this file: its tables are read from the player's own game folder.

A save file (account.sav, option.sav, slot_NN/progress.sav, slot_NN/caption.sav), all little-endian:

    0x00  u32 magic 0x01020304, u32 revision (the GameDataList's, which a save must be read with), u32 offset of the data
          section; zeros up to 0x28
    0x28  the flag table, 8-byte entries {u32 hash, u32 value}, flags grouped by type. A {0, k} entry closes group k. The
          last entry's hash is 0xa3db7114 and its value is the offset of the key table, below
    data  the values that do not fit a word: 64-bit integers, vectors, strings, arrays, binary (a flag's value is then
          the offset of its bytes, and they lie in this section, sharing no byte, none in the key table or past the end: a
          file whose table says otherwise is damaged and is refused when it is opened). The picture of caption.sav is one of them
    keys  at the offset in the last table entry, to the end of the file: the set of 64-bit keys that are true (the
          Bool64bitKey flags: one key per placed object, a chest, a Gold Skulltula, a heart piece ...), sorted, then one
          0 as the end. The only part of a file whose size changes

There is no checksum and no size field. A value is changed in place, every other byte stays, and a file read and written
unchanged is byte-for-byte what it was (SaveFile.to_bytes). A flag is named by the MurmurHash3 (x86, 32 bit, seed 0) of its
full name; the game's GameDataList says which flags exist and of which type, and nothing in it says a name. A struct
flag lists its members: the hash of each member's own name, and the hash of the flag that holds it (Struct.members).
"""
import bisect
import os
import re
import struct
import tempfile

MAGIC = 0x01020304
TABLE = 0x28
TAIL_HASH = 0xA3DB7114
MAX_FILE = 4 << 20   # (a save file is a few hundred kilobytes: anything larger is not one)


class Fail(Exception):
    """What went wrong, in a sentence for the person running the tool, and a `code` for a program (docs/dev/reference/save-editor.md lists
    them): given at every place that raises it, so rewording the sentence never changes the code. `extra` is more data for
    the --json error."""

    def __init__(self, message, code="error"):
        super().__init__(message)
        self.code, self.extra = code, {}


def murmur3(text):
    """MurmurHash3 x86 32-bit, seed 0, of the text's UTF-8: the game's flag hash."""
    data = text.encode() if isinstance(text, str) else bytes(text)
    c1, c2, h, n = 0xCC9E2D51, 0x1B873593, 0, len(data) // 4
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


# ---------------------------------------------------------------------------------------------------------------- zstd
def _zstd():
    """(decompress(data, dictionaries), compress(data)) from `zstandard`, else Python 3.14's `compression.zstd`.
    dictionaries: {dictionary id: bytes}, for the frames the game made with its dictionary."""
    try:
        import zstandard
    except ImportError:
        zstandard = None
    if zstandard is not None:
        def unpack(data, dictionaries):
            wanted = zstandard.get_frame_parameters(data).dict_id
            if wanted and wanted not in dictionaries:
                raise Fail("a game file was made with a zstd dictionary (%d) that Pack/ZsDic.pack.zs does not hold" % wanted, code="no_zstd")
            d = zstandard.ZstdDecompressor(dict_data=zstandard.ZstdCompressionDict(dictionaries[wanted]) if wanted else None)
            size = zstandard.frame_content_size(data)
            return d.decompress(data) if size > 0 else d.stream_reader(data).read()

        return unpack, lambda data: zstandard.ZstdCompressor(level=3, write_content_size=True).compress(data)
    try:
        from compression import zstd
    except ImportError:
        raise Fail("reading the game's files needs zstd: `python -m pip install zstandard`, or Python 3.14 or newer", code="no_zstd") from None

    def unpack(data, dictionaries):
        wanted = zstd.get_frame_info(data).dictionary_id
        if wanted and wanted not in dictionaries:
            raise Fail("a game file was made with a zstd dictionary (%d) that Pack/ZsDic.pack.zs does not hold" % wanted, code="no_zstd")
        return zstd.decompress(data, zstd_dict=zstd.ZstdDict(dictionaries[wanted]) if wanted else None)

    return unpack, lambda data: zstd.compress(data, level=3)


def zs_decompress(data, dictionaries=None):
    return _zstd()[0](data, dictionaries or {})


def zs_compress(data):
    return _zstd()[1](data)


def sarc(data):
    """{name: bytes} of a SARC archive."""
    e = "<" if data[6:8] == b"\xff\xfe" else ">"
    header, _, start = struct.unpack_from(e + "HxxII", data, 4)
    count = struct.unpack_from(e + "H", data, header + 6)[0]
    names, out = header + 12 + count * 16 + 8, {}
    for i in range(count):
        _, attr, lo, hi = struct.unpack_from(e + "4I", data, header + 12 + i * 16)
        o = names + (attr & 0xFFFFFF) * 4
        out[data[o:data.index(0, o)].decode()] = data[start + lo:start + hi]
    return out


def byml(d):
    """A BYML document of either byte order, with this engine's hash-keyed dictionaries (node types 0x20 and 0x21: the
    keys are then integers)."""
    e = "<" if d[:2] == b"YB" else ">"
    _, kt, st, root = struct.unpack_from(e + "HIII", d, 2)
    word = lambda o: struct.unpack_from(e + "I", d, o)[0]
    count = lambda o: word(o) >> 8 if e == "<" else word(o) & 0xFFFFFF   # (a node's count: the 3 bytes after its type byte)

    def table(o):
        if not o:
            return []
        n = count(o)
        offs = struct.unpack_from(e + "%dI" % (n + 1), d, o + 4)
        return [d[o + x:d.index(0, o + x)].decode("utf8", "replace") for x in offs[:n]]

    keys, strs = table(kt), table(st)

    def val(t, v):
        if t == 0xA0:
            return strs[v]
        if t in (0xA1, 0xA2):
            return d[v + 4:v + 4 + word(v)]
        if t in (0x20, 0x21, 0xC0, 0xC1):
            return node(v)
        if t == 0xD0:
            return bool(v)
        if t == 0xD1:
            return struct.unpack(e + "i", struct.pack(e + "I", v))[0]
        if t == 0xD2:
            return struct.unpack(e + "f", struct.pack(e + "I", v))[0]
        if t == 0xD3:
            return v
        if t == 0xD4:
            return struct.unpack_from(e + "q", d, v)[0]
        if t == 0xD5:
            return struct.unpack_from(e + "Q", d, v)[0]
        if t == 0xD6:
            return struct.unpack_from(e + "d", d, v)[0]
        if t == 0xFF:
            return None
        raise Fail("a game file holds a BYML value of type %#x that this tool does not read" % t, code="unsupported_game_file")

    def node(o):
        t, n = d[o], count(o)
        if t in (0x20, 0x21):
            w = 8 if t == 0x20 else 12
            ents = [struct.unpack_from(e + ("II" if t == 0x20 else "QI"), d, o + 4 + w * i) for i in range(n)]
            types = o + 4 + w * n
            return {h: val(d[types + i], v) for i, (h, v) in enumerate(ents)}
        if t == 0xC0:
            types, vals = o + 4, o + 4 + ((n + 3) & ~3)
            return [val(d[types + i], word(vals + 4 * i)) for i in range(n)]
        if t == 0xC1:
            out = {}
            for i in range(n):
                p = o + 4 + 8 * i
                out[keys[word(p) & 0xFFFFFF if e == "<" else word(p) >> 8]] = val(d[p + 3], word(p + 4))
            return out
        raise Fail("a game file holds a BYML node of type %#x that this tool does not read" % t, code="unsupported_game_file")

    return node(root)


# ------------------------------------------------------------------------------------------------------ the game's files
class GameFiles:
    """The player's own game files, as the game folder holds them: <game>/romfs/..., or the RomFS folder itself. Reads a
    file by its RomFS path; a .zs file comes back decompressed (the game's dictionary is read from Pack/ZsDic.pack.zs)."""

    def __init__(self, path):
        base = os.path.abspath(os.path.expanduser(str(path)))
        for root in (os.path.join(base, "romfs"), base):
            if os.path.isdir(os.path.join(root, "GameData")):
                self.root = root
                break
        else:
            raise Fail("%s holds no game files: --game takes the game folder (with its romfs folder) or the RomFS folder "
                       "(the one with GameData, Banc, RSDB ...)" % base, code="no_game")
        self._dictionaries = None

    def path(self, rel):
        return os.path.join(self.root, *rel.split("/"))

    def exists(self, rel):
        return os.path.isfile(self.path(rel))

    def match(self, folder, pattern):
        """The one file in a RomFS folder whose name matches the regular expression, as its RomFS path."""
        try:
            names = sorted(n for n in os.listdir(self.path(folder)) if re.fullmatch(pattern, n))
        except OSError:
            names = []
        if not names:
            raise Fail("the game folder %s has no %s/%s" % (self.root, folder, pattern), code="no_game")
        return folder + "/" + names[-1]

    def raw(self, rel):
        try:
            with open(self.path(rel), "rb") as f:
                return f.read()
        except OSError as e:
            raise Fail("cannot read the game file %s: %s" % (rel, e.strerror or e), code="no_game") from None

    def dictionaries(self):
        if self._dictionaries is None:
            self._dictionaries = {}
            if self.exists("Pack/ZsDic.pack.zs"):
                for blob in sarc(zs_decompress(self.raw("Pack/ZsDic.pack.zs"))).values():
                    ident = struct.unpack_from("<I", blob, 4)[0]   # (a zstd dictionary: magic, then its id)
                    if blob[:4] == b"\x37\xa4\x30\xec":
                        self._dictionaries[ident] = blob
        return self._dictionaries

    def load(self, rel):
        data = self.raw(rel)
        return zs_decompress(data, self.dictionaries()) if rel.endswith(".zs") else data

    def byml(self, rel):
        return byml(self.load(rel))

    def sarc(self, rel):
        return sarc(self.load(rel))


# ------------------------------------------------------------------------------------------------------- the flag list
class GameData:
    """The game's GameDataList: every flag by its hash, with its type and entry; the revision a save has to match."""

    def __init__(self, files):
        self.files = files
        rel = files.match("GameData", r"GameDataList\.Product\.\d+\.byml\.zs")
        self.flags = {}   # hash -> (type name, entry)
        for tn, entries in files.byml(rel)["Data"].items():
            for ent in entries:
                self.flags[ent["Hash"]] = (tn, ent)
        try:
            self.revision = int(files.raw(rel[:-len(".byml.zs")] + ".revision.txt").strip() or 0)
        except ValueError:
            raise Fail("the game's GameDataList revision file holds no number", code="no_game") from None
        self._names = {}

    def __contains__(self, h):
        return h in self.flags

    def type(self, h):
        return self.flags[h][0]

    def entry(self, h):
        return self.flags[h][1]

    def hash_of(self, name):
        """The hash a flag name or a number (0x1234abcd, or decimal) stands for."""
        try:
            return int(name, 16) if name.lower().startswith("0x") else int(name) if name.isdigit() else murmur3(name)
        except ValueError:
            raise Fail("%r is not a flag's hash: 0x and hexadecimal digits, or decimal digits" % name, code="bad_value") from None

    def find(self, name):
        """The hash of a flag called name, if the game has one; the name is then remembered for display."""
        h = murmur3(name)
        if h in self.flags:
            self._names.setdefault(h, name)
            return h
        return None

    def name(self, h):
        return self._names.get(h) or "%#010x" % h

    def struct_members(self, h):
        """{hash of a member's own name: hash of the flag that holds it} of a struct flag."""
        tn, ent = self.flags[h]
        if tn != "Struct":
            return {}
        return {m["Hash"]: m["Value"] for m in ent.get("DefaultValue", ())}

    def enum_values(self, h):
        return list(self.entry(h).get("RawValues", ()))

    def enum_name(self, h, value):
        for v in self.enum_values(h):
            if murmur3(v) == value:
                return v
        return "%#x" % value

    def enum_hash(self, h, value):
        if value not in self.enum_values(h):
            raise Fail("%r is not a value of that enum: %s" % (value, ", ".join(self.enum_values(h)[:30])), code="bad_value")
        return murmur3(value)


# ----------------------------------------------------------------------------------------------------------- a save file
class SaveFile:
    """One save file, in memory. get/set read and change the flags of the types below; has_key/add_key/remove_key the
    64-bit key set; to_bytes gives the file back (unchanged, byte for byte, when nothing was set)."""

    def __init__(self, data, game, name="save file"):
        if not 0x30 <= len(data) <= MAX_FILE:
            raise Fail("%s is %d bytes: not a save file" % (name, len(data)), code="damaged")
        self.name, self.game, self.b = name, game, bytearray(data)
        self.original = bytes(data)   # (exactly what the file held when it was read: a command compares the disk with it before it writes)
        magic, self.revision, self.start = struct.unpack_from("<III", self.b, 0)
        if magic != MAGIC:
            raise Fail("%s has no save header (%#x)" % (name, magic), code="damaged")
        if not TABLE < self.start <= len(self.b):
            raise Fail("%s: the data offset %d is outside the file" % (name, self.start), code="damaged")
        self.at = {}                  # hash -> offset of its table entry
        self.keys_at = None           # offset of the key table, from the table's last entry
        o = TABLE
        while o + 8 <= self.start:
            h, v = struct.unpack_from("<II", self.b, o)
            if h == TAIL_HASH:
                self.keys_at = v
                break
            if h:
                self.at[h] = o
            o += 8
        self.keys = None              # sorted list of the true keys
        if self.keys_at is not None:
            if not self.start <= self.keys_at <= len(self.b) - 8 or (len(self.b) - self.keys_at) % 8:
                raise Fail("%s: the key table (offset %d of %d) does not fit the file" % (name, self.keys_at, len(self.b)), code="damaged")
            n = (len(self.b) - self.keys_at) // 8
            keys = list(struct.unpack_from("<%dQ" % n, self.b, self.keys_at))
            if not keys or keys[-1] != 0:
                raise Fail("%s: the key table does not end in 0" % name, code="damaged")
            keys.pop()
            if keys != sorted(keys) or len(set(keys)) != len(keys):
                raise Fail("%s: the key table is not sorted: not written by the game, so not edited" % name, code="damaged")
            self.keys = keys
        self._check_storage(len(self.b) if self.keys_at is None else self.keys_at)

    def _check_storage(self, end):
        """Every value the table keeps outside its entry (a string, a vector, a 64-bit number, an array: the entry's word is its
        offset) lies inside the data section, from the table's end to the key table, and no two share a byte. The offsets are
        the file's own: an edit that followed a damaged one would write into the table or the keys, or past the end of the file
        (a slice assignment there appends). A flag this game's list does not name is not judged: its length is not known."""
        spans = []
        for h, o in self.at.items():
            entry = self.game.flags.get(h)
            if entry is None:
                continue
            tn, w = entry[0], struct.unpack_from("<I", self.b, o + 4)[0]
            if tn == "Vector3":
                n = 12
            elif tn in ("UInt64", "Int64"):
                n = 8
            elif tn.startswith("String") and not tn.endswith("Array"):
                n = int(tn[6:])
            elif tn in ("IntArray", "UIntArray", "EnumArray"):
                n = 4 + (4 * struct.unpack_from("<I", self.b, w)[0] if self.start <= w <= end - 4 else 0)     # (the count, then the elements)
            else:
                continue
            if w < self.start or w + n > end:
                raise self._storage_fail("the value of %s (%d bytes at offset %d) lies outside the data section (offsets %d to %d)"
                                         % (self.game.name(h), n, w, self.start, end))
            spans.append((w, w + n, h))
        spans.sort()
        for (_, stop, first), (begin, _, second) in zip(spans, spans[1:]):
            if begin < stop:
                raise self._storage_fail("the values of %s and %s share bytes (the second starts at offset %d, the first runs to %d)"
                                         % (self.game.name(first), self.game.name(second), begin, stop))

    def _storage_fail(self, what):
        if self.revision != self.game.revision:     # (another version's list may give a flag another type: its layout is not this one's)
            return Fail("%s: its values do not fit this game's flag list (%s)" % (self.revision_problem(), what), code="other_version")
        return Fail("%s: %s" % (self.name, what), code="damaged")

    @classmethod
    def read(cls, path, game):
        try:
            with open(path, "rb") as f:
                data = f.read(MAX_FILE + 1)
        except OSError as e:
            raise Fail("cannot read %s: %s" % (path, e.strerror or e), code="io_error") from None
        return cls(data, game, os.path.basename(os.path.dirname(os.path.abspath(path))) + "/" + os.path.basename(path))

    # -- the game's own revision of the flag list
    def revision_problem(self):
        if self.revision != self.game.revision:
            return ("%s was saved by another game version (flag list revision %d; this game's is %d)"
                    % (self.name, self.revision, self.game.revision))
        return None

    # -- flags
    def has(self, h):
        return h in self.at and h in self.game.flags

    def type(self, h):
        return self.game.type(h)

    def _word(self, h):
        return struct.unpack_from("<I", self.b, self.at[h] + 4)[0]

    def get(self, h, default=None):
        if not self.has(h):
            return default
        tn, w = self.type(h), self._word(h)
        if tn == "Bool":
            return bool(w)
        if tn == "Int":
            return struct.unpack("<i", struct.pack("<I", w))[0]
        if tn in ("UInt", "Enum"):
            return w
        if tn == "Float":
            return struct.unpack("<f", struct.pack("<I", w))[0]
        if tn == "Vector3":
            return struct.unpack_from("<3f", self.b, w)
        if tn in ("UInt64", "Int64"):
            return struct.unpack_from("<Q" if tn == "UInt64" else "<q", self.b, w)[0]
        if tn.startswith("String") and not tn.endswith("Array"):
            n = int(tn[6:])
            return bytes(self.b[w:w + n]).split(b"\0")[0].decode("utf8", "replace")
        if tn in ("IntArray", "UIntArray", "EnumArray"):
            n = struct.unpack_from("<I", self.b, w)[0]
            return list(struct.unpack_from("<%d%s" % (n, "i" if tn == "IntArray" else "I"), self.b, w + 4))
        raise Fail("%s: a %s flag is not one this tool reads" % (self.game.name(h), tn), code="unsupported_save")

    def set(self, h, value):
        """Changes a flag's value in place. A value that does not fit the flag's type is a refusal (out_of_range or bad_value),
        never a struct, int or float exception, and then nothing in the file has changed."""
        try:
            self._store(h, value)
        except (struct.error, OverflowError):      # (a number too big for 32 or 64 bits, a float too large for 32)
            raise Fail("%s: %r does not fit a %s flag" % (self.game.name(h), value, self.type(h)), code="out_of_range") from None
        except (ValueError, TypeError):            # (text that is no number or cannot be written as UTF-8, a value of the wrong shape)
            raise Fail("%s: %r is not a value a %s flag takes" % (self.game.name(h), value, self.type(h)), code="bad_value") from None

    def _store(self, h, value):
        if not self.has(h):
            raise Fail("%s is not in %s" % (self.game.name(h), self.name), code="unknown_flag")
        tn, o, w = self.type(h), self.at[h] + 4, self._word(h)
        if tn == "Bool":
            self._put("<I", o, 1 if value else 0)
        elif tn == "Int":
            self._put("<i", o, int(value))
        elif tn == "UInt":
            self._put("<I", o, int(value) & 0xFFFFFFFF)
        elif tn == "Enum":
            self._put("<I", o, value if isinstance(value, int) else self.game.enum_hash(h, value))
        elif tn == "Float":
            self._put("<f", o, float(value))
        elif tn in ("UInt64", "Int64"):
            self._put("<Q" if tn == "UInt64" else "<q", w, int(value))
        elif tn == "Vector3":
            if len(value) != 3:
                raise Fail("%s is a vector: three numbers, x, y, z (not %r)" % (self.game.name(h), value), code="bad_value")
            self._put("<3f", w, *map(float, value))
        elif tn.startswith("String") and not tn.endswith("Array"):
            n, raw = int(tn[6:]), str(value).encode()
            if len(raw) >= n:
                raise Fail("%r is longer than a %s holds" % (value, tn), code="bad_value")
            self.b[w:w + n] = raw + bytes(n - len(raw))
        elif tn in ("IntArray", "UIntArray", "EnumArray"):
            idx, v = value   # one element: (index, value)
            n = struct.unpack_from("<I", self.b, w)[0]
            if not 0 <= idx < n:
                raise Fail("index %d is outside the %d elements of %s" % (idx, n, self.game.name(h)), code="out_of_range")
            if tn == "EnumArray" and not isinstance(v, int):
                v = self.game.enum_hash(h, v)
            self._put("<i" if tn == "IntArray" else "<I", w + 4 + 4 * idx, v)
        else:
            raise Fail("%s is a %s flag; this tool does not write that type" % (self.game.name(h), tn), code="unsupported_save")

    def _put(self, fmt, offset, *values):
        """struct.pack_into, but a value that does not fit raises before a byte has changed (pack_into writes its low bytes first)."""
        data = struct.pack(fmt, *values)
        self.b[offset:offset + len(data)] = data

    # -- the 64-bit keys
    def has_key(self, key):
        if self.keys is None:
            return False
        i = bisect.bisect_left(self.keys, key)
        return i < len(self.keys) and self.keys[i] == key

    def add_key(self, key):
        """True when it was not there."""
        if self.keys is None:
            raise Fail("%s has no key table" % self.name, code="damaged")
        i = bisect.bisect_left(self.keys, key)
        if i < len(self.keys) and self.keys[i] == key:
            return False
        self.keys.insert(i, key)
        return True

    def remove_key(self, key):
        """True when it was there."""
        if self.keys is None:
            return False
        i = bisect.bisect_left(self.keys, key)
        if i < len(self.keys) and self.keys[i] == key:
            del self.keys[i]
            return True
        return False

    def to_bytes(self):
        if self.keys is None:
            return bytes(self.b)
        # (the values changed in place are in self.b; the key table is rebuilt from the sorted set)
        return bytes(self.b[:self.keys_at]) + struct.pack("<%dQ" % (len(self.keys) + 1), *self.keys, 0)


# ------------------------------------------------------------------------------------------------------------- writing
def write_atomic(path, data):
    """Writes the file next to its place and renames it over: a reader sees the old file or the new one, never half."""
    folder = os.path.dirname(os.path.abspath(path))
    fd, tmp = tempfile.mkstemp(dir=folder, prefix="." + os.path.basename(path) + ".")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        if os.path.exists(path):
            try:
                os.chmod(tmp, os.stat(path).st_mode & 0o7777)
            except OSError:
                pass
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise

