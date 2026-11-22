"""(hookshot) The mods' ExeFS patches, applied to the game's code when it is built: IPS, IPS32 and IPSwitch (.pchtxt) files
for the game's main.

Longshot compiles the game's code ahead of time, so a patch to its instructions cannot be applied when the game runs: here
the patch files of the mods are read when the game is built (nx2/make_game.py), and the lift (nx2/image.py)
writes them into main's image before it relocates and translates it, as emulators and Atmosphere apply a patch file to the
module before its dynamic linker runs. The code is then translated from the patched instructions, and image.bin holds the
patched data. A new patch file or a changed one applies at the next build; the game says so in
the Insert menu's Mods tab (host/mods.c reads exefs_patches.txt, which this writes into the game folder). A mod that is
there at the build is switched on or off at a start, without a build: the patches of a mod that is off are built in too,
and the code a mod changes is translated both ways (nx2/exefs_switch.py, which also says what is not switched).

The mods are those host/mods.c finds: <mods>/<name>/exefs/*.ips and *.pchtxt, <mods> the game folder's "mods" folder (or
HOS_MODS), a mod any folder up to four deep holding romfs, exefs or cheats (but not mod.json: a manifest mod's patches
are never applied this way), or a patch set as console packs lay it out:
a folder in an "exefs_patches" folder that holds patch files (atmosphere/exefs_patches/<name>/*.ips, its files right in
it), folders starting with '-' or '_' left out, the
order and switches of mods.json (the Mods tab's: list_file), the rest after the named ones by name and on. Where two files
write the same byte the later one in the list wins, also where it writes the game's own byte, and both files' notes and the
build's log say where (overlaps). A file is for the game when its build id is main's: an IPS file's name,
a pchtxt file's @nsobid line (trailing zeros may be left out). Offsets are as emulators read them: IPS offsets count the
NSO header (0x100 bytes) before main's image; a pchtxt offset adds its `@flag offset_shift` first. A pchtxt patch line
applies between @enabled and @disabled; @stop ends the file.

A file is unsupported as a whole when a write falls outside main's image or into the dynamic linker's tables or a
function pointer it binds (the lift relocates main itself, from the tables as the game ships them). Bytes into a word the
dynamic linker fills with an explicit addend change nothing, as on the console (the relocation writes over them).
A write into the padding after the code (a code cave) makes that padding code the lift translates. A hook entered by a
BL the patches wrote that goes back with a B to the call's next instruction has that B written as RET when the hook is
entered from that call alone (the lift makes BL a C call: the B would run the rest of the caller inside the call), and
the file's note names it; when it is entered from elsewhere too, the B stays and the note says so (make_returns).

  python -I nx2/exefs_patches.py --exefs <dir> --game <game folder> [--user <folder>] [--out <json>] [--list <txt>]

The parse of the three formats follows valentderah/totk-pc-recomp tools/exefs_patches.py (MIT):
Copyright (c) 2026 Valiantsin Dzerakh
Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation
files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy,
modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
"""
import hashlib
import argparse
import json
import os
import re
import struct
import sys

NSO_HEADER = 0x100
ENV = "OOT_EXEFS_PATCHES"   # (the lift's: the JSON this writes, nx2/image.py applies it)


def fnv32(data):
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


# exefs_patches.txt's first line starts with this (and a format number) from the builds that ask before they take a mod's
# code. The migration (taken_before, host/mods.c built_before) reads only a list without it: one a build from before wrote
LIST_HEADER = "# exefs_patches.txt "
LIST_FORMAT = 2
LIST_TEXT_MAX = 16 << 20   # (host/mods.c read_text: a list of this many bytes or more is not read)


def listable(name):
    """False for a name exefs_patches.txt cannot hold as it is, so that no mod's or file's name makes a line or a field of its
    own there (host/mods.c listable): one with a tab, a carriage return or a line feed in it, or that is not UTF-8 text (the
    file's). A mod with such a name, or with a code file so named, is never accepted, and its lines are left out"""
    if any(c in name for c in "\t\r\n"):
        return False
    try:
        name.encode("utf-8")
    except UnicodeEncodeError:   # (a Linux name that is not UTF-8: os.listdir's surrogate escapes)
        return False
    return True


# ---- the mods, as host/mods.c finds and orders them

def mods_root(game):
    return os.environ.get("HOS_MODS") or os.path.join(game, "mods")


def patch_set(path):
    """True for a folder in an "exefs_patches" folder (any case) that holds .ips or .pchtxt files and no romfs, exefs or
    cheats folder: Atmosphere's atmosphere/exefs_patches/<name>/, a mod whose patch files are right in it (host/mods.c
    find_mods and patch_set). One that has such a folder is a mod of the usual layout, its code in its exefs folder: the
    game hashes it so, and the build must take the same files"""
    if os.path.basename(os.path.dirname(os.path.normpath(path))).lower() != "exefs_patches":
        return False
    if any(os.path.isdir(os.path.join(path, p)) for p in ("romfs", "exefs", "cheats")):
        return False
    try:
        return any(n.lower().endswith((".ips", ".pchtxt")) and os.path.isfile(os.path.join(path, n)) for n in os.listdir(path))
    except OSError:
        return False


def find_mods(root):
    """[(name, path)] of the mod folders under root: a folder holding romfs, exefs or cheats, or a patch set (patch_set), up to
    four deep; '-' and '_' left out (host/mods.c find_mods). A folder holding mod.json is a manifest mod and is left out
    with what is below it: its code is the unsafe tier's, behind a grant of its own, never the emulator path's (host/mods.c
    applies none of its patches or cheats either; assets/modding/docs/manifest.md)"""
    out = []

    def walk(d, name, depth):
        if depth > 0 and os.path.isfile(os.path.join(d, "mod.json")):
            return
        if depth > 0 and (any(os.path.isdir(os.path.join(d, p)) for p in ("romfs", "exefs", "cheats")) or patch_set(d)):
            out.append((name, d))
            return
        if depth >= 4:
            return
        try:
            entries = sorted(os.listdir(d))
        except OSError:
            return
        for e in entries:
            if e.startswith((".", "-", "_")) or not os.path.isdir(os.path.join(d, e)):
                continue
            walk(os.path.join(d, e), name + "/" + e if name else e, depth + 1)

    if os.path.isdir(root):
        walk(root, "", 0)
    return out


# ---- mods.json: the mods' order and switches, read as host/mods.c reads it (host/mods_list.c has the file's rules)

LIST_NAME = "mods.json"
OLD_LIST_NAME = "longshot_mods.txt"   # (the list of builds before mods.json, in the game folder: read while there is no mods.json)
LIST_NOTE = os.path.join("modcache", "mods_json.txt")   # (host/mods.c note_state_file: where the game last read its list)
LIST_MAX = 1 << 20    # (host/mods_list.h MODS_LIST_MAX: a file of this many bytes or more is not a list)
LIST_DEPTH = 64       # (host/mods_list.h MODS_LIST_DEPTH)


def _absolute(path):
    """A whole path as host/options_path.c tells one: on Windows it starts with a separator or a drive, elsewhere with /"""
    return (path[:1] in ("/", "\\") or path[1:2] == ":") if os.name == "nt" else path[:1] == "/"


def list_file(game, user=None, environ=None, log=None, mods=None):
    """Where mods.json is: the file the build is given (mods: make_game.py --mods, the list the launcher names to the game
    with HOS_MODS_LIST), else by the game's rule (host/mods.c state_file: beside the player's settings file, which
    host/options_path.c chooses): the folder of $HOS_OPTIONS_FILE; else the user folder the game is started with (--user: the
    launcher's, a relative one whole against the game folder); else, the build not being told one, where the game itself
    last read the list (its note in the game folder, which the game writes when that is not the game folder); else the game
    folder. A note is followed only when it holds a whole path to a file that is there: what it says, and why it is not
    followed, goes to log"""
    if mods:
        return os.path.abspath(mods)
    environ = os.environ if environ is None else environ
    own = environ.get("HOS_OPTIONS_FILE")
    if own:
        return os.path.join(os.path.dirname(os.path.abspath(own)), LIST_NAME)
    if user:
        return os.path.join(os.path.abspath(os.path.join(game, user)), LIST_NAME)
    beside, note = os.path.join(game, LIST_NAME), os.path.join(game, LIST_NOTE)
    log = log or (lambda line: None)
    try:
        with open(note, "rb") as f:
            raw = f.read(1 << 16)
    except OSError:
        return beside
    try:
        noted = raw.decode("utf-8").splitlines()[0].strip()
    except (ValueError, IndexError):
        noted = ""
    if not _absolute(noted):
        log("exefs: warning: %s does not hold a whole path (%r): not followed, the mods' list is the game folder's" % (note, noted[:200]))
        return beside
    if not os.path.exists(noted):
        log("exefs: warning: %s names %s, which is not there: not followed, the mods' list is the game folder's (start the game "
            "once, or tell the build the user folder: --user)" % (note, noted))
        return beside
    log("exefs: the mods' list is where the game last read it (%s names it; --user <folder> tells the build instead)" % note)
    return noted


class _Object(list):
    """A JSON object as its (key, value) pairs in the file's order: a key that is there twice is seen"""


def _no_constant(name):
    raise ValueError("%s is not JSON" % name)


def _strict(value, depth=1):
    """What Python's json takes and host/mods_list.c does not: a NUL or half a surrogate pair in a string (from an escape),
    arrays and objects more than LIST_DEPTH deep inside each other"""
    if isinstance(value, str):
        if any(c == "\0" or "\ud800" <= c <= "\udfff" for c in value):
            raise ValueError("a NUL or half a surrogate pair in a string")
    elif isinstance(value, list):
        if depth > LIST_DEPTH:
            raise ValueError("arrays and objects too deep inside each other")
        for item in value:
            for part in (item if isinstance(value, _Object) else (item,)):
                _strict(part, depth + 1)


def parse_list(raw):
    """[(id, on)] of mods.json's bytes, in the list's order; ValueError saying why when it is not a list (parse_entries)"""
    return [(ident, on) for ident, on, _ in parse_entries(raw)]


def parse_entries(raw):
    """[(id, on, accepted)] of mods.json's bytes, in the list's order: accepted the entry's "accepted" (the hash of the code the
    player accepted: code_hash), None when it has none, "" when it is not a string; ValueError saying why when it is not a
    list (host/mods_list.c
    mods_list_parse: one JSON object in UTF-8, "mods" an array of objects with one "id", a string, and at most one "enabled",
    true or false; "cheats" an object; each of the two at most once)"""
    if len(raw) >= LIST_MAX:
        raise ValueError("it is too large")
    try:
        top = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=_Object, parse_constant=_no_constant,
                         parse_int=lambda digits: 0, parse_float=lambda digits: 0.0)
    except RecursionError:
        raise ValueError("arrays and objects too deep inside each other") from None
    _strict(top)
    if not isinstance(top, _Object):
        raise ValueError("it is not a JSON object")
    keys = [k for k, _ in top]
    if keys.count("mods") > 1 or keys.count("cheats") > 1:
        raise ValueError('"mods" or "cheats" twice')
    members = dict(top)
    if "cheats" in members and not isinstance(members["cheats"], _Object):
        raise ValueError('"cheats" is not an object')
    mods = members.get("mods", [])
    if type(mods) is not list:
        raise ValueError('"mods" is not an array')
    out = []
    for entry in mods:
        if not isinstance(entry, _Object):
            raise ValueError('an entry of "mods" is not an object')
        keys = [k for k, _ in entry]
        fields = dict(entry)
        if keys.count("id") != 1 or type(fields["id"]) is not str:
            raise ValueError('an entry of "mods" without one "id" that is a string')
        on = fields.get("enabled", True)
        if keys.count("enabled") > 1 or (on is not True and on is not False):
            raise ValueError('a mod\'s "enabled" is not true or false, once')
        # ("accepted" twice: the first one counts, as host/mods_list.c mods_list_mod_string finds it; there and not a string,
        # JSON's null too: "", which matches no hash and is no migration)
        given = [v for k, v in entry if k == "accepted"]
        out.append((fields["id"], on, None if not given else given[0] if type(given[0]) is str else ""))
    return out


def old_list(text):
    """[(id, on)] of longshot_mods.txt's lines, "on <name>" and "off <name>" (host/mods.c read_old_state: lines end at
    carriage returns and line feeds, nothing else)"""
    out = []
    for line in re.split("[\r\n]+", text):
        for word, on in (("on ", True), ("off ", False)):
            if line.startswith(word):
                out.append(("local/" + line[len(word):], on))
    return out


def name_key(name):
    """A mod's name as host/mods.c sorts the mods no list names (mod_cmp, _stricmp: by bytes, A to Z as a to z and no other
    letter changed)"""
    try:
        raw = name.encode("utf-8", "surrogateescape")
    except UnicodeEncodeError:
        raw = name.encode("utf-8", "surrogatepass")
    return bytes(c + 32 if 65 <= c <= 90 else c for c in raw)


def read_list(path):
    """[(id, on)] of the mods.json at path; OSError or ValueError when it cannot be read or is not a list"""
    return [(ident, on) for ident, on, _ in read_entries(path)]


def read_entries(path):
    """[(id, on, accepted)] of the mods.json at path (parse_entries); OSError or ValueError as read_list"""
    with open(path, "rb") as f:
        return parse_entries(f.read(LIST_MAX))   # (no more is read: a file of that size is refused)


TRUST_SUFFIX = "-trust.json"   # (host/mods_trust.h MODS_TRUST_SUFFIX)


def trust_file(list_path, game=None):
    """The trust file of a list (host/mods_trust.c mods_trust_path): its name without ".json" (when it has it), then
    "-trust.json", beside it (mods.json's is mods-trust.json); in the game folder when the list is in the game folder's user/
    folder, which the sandbox lets the game write. It keeps the code the player accepted ("accepted") and the unsafe tier's
    grants, where the confined game cannot write; the build reads acceptance there alone"""
    folder, name = os.path.split(list_path)
    head = name[:-5] if name.endswith(".json") and len(name) > 5 else name
    if game and os.path.basename(folder) == "user" and \
            os.path.normcase(os.path.abspath(os.path.dirname(folder))) == os.path.normcase(os.path.abspath(game)):
        folder = game
    return os.path.join(folder, head + TRUST_SUFFIX)


def read_trust(list_path, log=None, game=None):
    """({id: accepted}, bad) of the trust file beside the list at list_path (parse_entries: the first "accepted" of an
    entry counts, "" one that is not a string, None none): an "accepted" in mods.json itself is no acceptance. bad when the
    file is there and not a list (as host/mods.c trust_bad: nothing of it counts, and no hash is taken once); ({}, False)
    with no file"""
    path = trust_file(list_path, game) if list_path else None
    if not path or not os.path.exists(path):
        return {}, False
    try:
        entries = read_entries(path)
    except (OSError, ValueError) as e:
        if log:
            log("exefs: %s is not a list (%s): no mod's code is accepted from it, as in the game" % (path, e))
        return {}, True
    out = {}
    for ident, _, acc in entries:
        out.setdefault(ident, acc)   # (an id twice: its first entry counts)
    return out, False


def ordered(mods, state_path, old_path=None, log=None, beside=None, accepted=None):
    """[(name, path, on)] in the list's order: those mods.json (state_path) names, in its order and with its switches, then
    the rest by name, on (host/mods.c read_state). A mod's id there is "local/" and its name, byte for byte. A file that is
    not a list names nothing, as in the game. With no mods.json there: the game folder's (beside), which the game copies
    into the user folder at its next start (host/mods.c carry_state), when that is a list; else the list of a build before
    mods.json (old_path, longshot_mods.txt). Which was read goes to log. Nothing is written or renamed. accepted, a dict when
    given, takes each named id's "accepted" (parse_entries: None for none), and "" -> True when state_path is not a list
    (as host/mods.c list_bad: nothing of it counts, no acceptance is taken once)"""
    log = log or (lambda line: None)
    mods = sorted(mods, key=lambda m: name_key(m[0]))
    named, source = [], None
    if os.path.exists(state_path):
        source = state_path
        try:
            named = read_entries(state_path)
        except (OSError, ValueError) as e:
            log("exefs: %s is not a list of mods (%s): every mod is on, in the order of the folders' names, as in the game"
                % (state_path, e))
            if accepted is not None:
                accepted[""] = True
    else:
        if beside and os.path.exists(beside):
            try:
                named, source = read_entries(beside), beside
            except (OSError, ValueError) as e:
                log("exefs: %s is not a list of mods (%s): not read, as the game does not copy it to %s" % (beside, e, state_path))
        if source is None and old_path and os.path.exists(old_path):
            try:
                with open(old_path, encoding="utf-8", errors="replace") as f:
                    named, source = [e + (None,) for e in old_list(f.read())], old_path
            except OSError:
                pass
    log("exefs: the mods' order and switches: %s" % (source or "no list (every mod on, by name)"))
    out, placed = [], set()
    by_id = {"local/" + name: (name, path) for name, path in mods}
    for ident, on, acc in named:
        if accepted is not None and ident not in accepted:   # (an id twice: its first entry counts)
            accepted[ident] = acc
        if ident in by_id and ident not in placed:
            out.append(by_id[ident] + (on,))
            placed.add(ident)
    out += [(n, p, True) for n, p in mods if "local/" + n not in placed]
    return out


def patch_dir(mod_path):
    """Where a mod's patch files are: its exefs folder, or the patch set itself"""
    return mod_path if patch_set(mod_path) else os.path.join(mod_path, "exefs")


def patch_files(mod_path):
    """The .ips and .pchtxt files of a mod's exefs folder (or of a patch set), by name"""
    d = patch_dir(mod_path)
    try:
        names = sorted(os.listdir(d))
    except OSError:
        return []
    return [n for n in names if n.lower().endswith((".ips", ".pchtxt")) and os.path.isfile(os.path.join(d, n))]


# ---- a mod's code, and the player's acceptance of it (host/mods.c code_hash, check_code)

def code_files(mod_path):
    """The code files of a mod's exefs folder: its patch files (.ips, .pchtxt) and code modules (subsdk*), any case, in the
    order of their names' bytes; of a patch set (atmosphere/exefs_patches/<name>/), its patch files, which are in the folder
    itself (it has no modules): without them its code was taken unasked, as a mod without code"""
    if patch_set(mod_path):
        return sorted(patch_files(mod_path), key=lambda n: n.encode("utf-8", "surrogateescape"))
    d = os.path.join(mod_path, "exefs")
    try:
        names = os.listdir(d)
    except OSError:
        return []
    names = [n for n in names if (n.lower().endswith((".ips", ".pchtxt")) or n.lower().startswith("subsdk"))
             and os.path.isfile(os.path.join(d, n))]
    return sorted(names, key=lambda n: n.encode("utf-8", "surrogateescape"))


CODE_FILE_MAX = 64 << 20   # (host/mods.c CODE_FILE_MAX: a code file larger than this is not read, and its mod never accepted)
_read = {}   # (code_bytes: (path, size, mtime) -> the bytes read; emptied when a build's collection starts, collect)


def code_bytes(path):
    """A code file's bytes, read once for a build: those its mod's hash was made of (code_hash) are those the build parses and
    builds in (collect, nx2/exefs_modules.py collect), while the file's size and time are the same. None when it cannot be
    read or is larger than CODE_FILE_MAX, which is not read at all"""
    try:
        st = os.stat(path)
        key = (os.path.abspath(path), st.st_size, st.st_mtime_ns)
        if st.st_size > CODE_FILE_MAX:
            return None
        if key in _read:
            return _read[key]
        with open(path, "rb") as f:
            raw = f.read(CODE_FILE_MAX + 1)
    except OSError:
        return None
    if len(raw) > CODE_FILE_MAX:   # (it grew while it was read)
        return None
    _read[key] = raw
    return raw


def code_hash(mod_path):
    """The hash of a mod's code, as mods-trust.json's "accepted" keeps it: SHA-256 over each code file (code_files) as its
    name's bytes, a 0 byte, its size (8 bytes, little-endian) and its bytes: "sha256:<64 hex>"; None for a mod without code,
    "unreadable" when a code file cannot be read or is larger than CODE_FILE_MAX (never accepted; such a file is not read),
    "unnamed" when a code file's name is not listable (never accepted; no file is read).
    It says that the code is the one the player accepted: an update cannot be made to have the same hash (FNV-1a's, before,
    could be made to collide), so a changed mod asks again"""
    names = code_files(mod_path)
    if not names:
        return None
    if not all(listable(n) for n in names):
        return "unnamed"
    # (every file's size first: one over CODE_FILE_MAX, or not there, makes the mod unreadable before any of its files is read)
    try:
        if any(os.stat(os.path.join(patch_dir(mod_path), n)).st_size > CODE_FILE_MAX for n in names):
            return "unreadable"
    except OSError:
        return "unreadable"
    h = hashlib.sha256()
    for n in names:
        raw = code_bytes(os.path.join(patch_dir(mod_path), n))   # (a patch set's files are in it)
        if raw is None:
            return "unreadable"
        h.update(n.encode("utf-8", "surrogateescape") + b"\0" + len(raw).to_bytes(8, "little") + raw)
    return "sha256:" + h.hexdigest()


def taken_before(game, name, mod_path):
    """The migration from the builds before mods asked first (host/mods.c built_before): every patch file of the mod, as it is
    now, is one the last build applied (the game folder's exefs_patches.txt: code, data, or nothing to apply in this version),
    and it has no code module. Only for a mod the trust file has no "accepted" for, and only from a list a build before wrote:
    one whose first line does not start with LIST_HEADER (a list of these builds is never a way to take a mod's code unasked,
    whatever names it holds). The list is read as the game reads it (host/mods.c built_before, read_text): under 16 MB, up to
    a NUL, lines ending at line feeds alone (a carriage return before one dropped), the first line for a file counting, a
    line starting with '#' a comment (so a mod whose name does is never taken); a line's kind is exactly code, data or
    empty, as a build before wrote them (never this branch's code+switch<n>, which no list the migration reads has)"""
    files = code_files(mod_path)
    if not files or any(not n.lower().endswith((".ips", ".pchtxt")) for n in files) or not listable(name) or name.startswith("#"):
        return False
    try:
        with open(os.path.join(game, "exefs_patches.txt"), "rb") as f:
            raw = f.read(LIST_TEXT_MAX)
    except OSError:
        return False
    if len(raw) >= LIST_TEXT_MAX:   # (read_text: a file of 16 MB or more is not read)
        return False
    text = raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")
    lines = [line[:-1] if line.endswith("\r") else line for line in text.split("\n")]
    if lines[0].startswith(LIST_HEADER):
        return False
    if any(line.count("\t") > 4 for line in lines):   # (more fields than mod, file, hash, kind, note: a name held a tab and
        return False                                  # may forge another mod's line, so the list is not migrated from)
    built = {}
    for line in lines:
        parts = line.split("\t")
        if len(parts) >= 4 and not line.startswith("#"):
            built.setdefault((parts[0], parts[1], parts[2]), parts[3])
    for n in files:
        raw = code_bytes(os.path.join(patch_dir(mod_path), n))   # (bounded: one over CODE_FILE_MAX is not read, and not taken)
        if raw is None:
            return False
        h = "%08x" % fnv32(raw)
        if built.get((name, n, h)) not in ("code", "data", "empty"):
            return False
    return True


# ---- the formats: {offset in main's image: byte}

def same_build(name, build_id):
    """True when name (hex, any case, trailing zeros left out or not) is main's build id (hex)"""
    name = name.strip().lower()
    return bool(re.fullmatch(r"[0-9a-f]{1,64}", name)) and name.ljust(64, "0") == build_id.lower().ljust(64, "0")


def parse_ips(data, limit=None):
    """IPS (PATCH ... EOF, 3-byte offsets) or IPS32 (IPS32 ... EEOF, 4-byte offsets); ValueError when it is neither. limit:
    main's image's: a run (an RLE record, up to 65535 bytes from 3 of the file) that writes past it, or records that write
    more bytes together than it has, stop the parse (ValueError) before they are expanded, so a small file cannot make the
    build fill gigabytes; such a file is unsupported as one that writes outside main is"""
    if data[:5] == b"PATCH":
        width, end, at = 3, b"EOF", 5
    elif data[:5] == b"IPS32":
        width, end, at = 4, b"EEOF", 5
    else:
        raise ValueError("not an IPS or IPS32 file")
    writes, total = {}, 0
    while True:
        if data[at:at + len(end)] == end and at + len(end) >= len(data) - 3:
            return writes
        if at + width + 2 > len(data):
            raise ValueError("the IPS file is cut short")
        off = int.from_bytes(data[at:at + width], "big")
        size = int.from_bytes(data[at + width:at + width + 2], "big")
        at += width + 2
        if size:
            body = data[at:at + size]
            at += size
        else:   # (a run: 2-byte length, 1 byte)
            run = int.from_bytes(data[at:at + 2], "big")
            if limit is not None and off - NSO_HEADER + run > limit:
                raise ValueError("it writes outside the game's code module at main+%X" % max(off - NSO_HEADER, limit))
            body = data[at + 2:at + 3] * run
            at += 3
        total += len(body)
        if limit is not None and total > limit:
            raise ValueError("it writes more bytes than the game's code module has")
        if len(body) != (size or len(body)):
            raise ValueError("the IPS file is cut short")
        for i, b in enumerate(body):
            writes[off - NSO_HEADER + i] = b


def pchtxt_value(token):
    """The bytes of a pchtxt value: hex digits in byte order, or a quoted string with C escapes"""
    if token.startswith('"'):
        if not token.endswith('"') or len(token) < 2:
            raise ValueError("a string without its closing quote: %s" % token)
        return token[1:-1].encode("utf-8").decode("unicode_escape").encode("latin-1")
    if len(token) % 2 or not re.fullmatch(r"[0-9A-Fa-f]+", token):
        raise ValueError("not a hex value: %s" % token)
    return bytes.fromhex(token)


def parse_pchtxt(text):
    """(build id or None, {offset in main's image: byte}) of an IPSwitch file"""
    bid, shift, enabled, writes = None, 0, False, {}
    for raw in text.splitlines():
        line = raw.split("//", 1)[0].strip()
        if not line:
            continue
        if line.startswith("@stop"):
            break
        if line.startswith("@nsobid-"):
            bid = line[len("@nsobid-"):].strip()
        elif line.startswith("@enabled"):
            enabled = True
        elif line.startswith("@disabled"):
            enabled = False
        elif line.startswith("@flag"):
            f = line.split()
            if len(f) >= 3 and f[1] == "offset_shift":
                shift = int(f[2], 0)
        elif line.startswith("@") or not enabled:
            continue
        else:
            m = re.fullmatch(r"([0-9A-Fa-f]+)\s+(\".*\"|\S+)", line)
            if not m:
                continue   # (a title in brackets or a line of text)
            off = int(m.group(1), 16) + shift - NSO_HEADER
            for i, b in enumerate(pchtxt_value(m.group(2))):
                writes[off + i] = b
    return bid, writes


# ---- what a write meets in main

class Main:
    """main's image as loaded (before relocation), its code, the dynamic linker's tables and the words it binds"""

    def __init__(self, nso_main):
        n = nso_main
        self.image = n.image
        self.build_id = n.build_id
        text_off, text_size, _ = n.segments[0]
        self.code_end = n.segments[1][0]   # (the code with its padding up to .rodata)
        self.text_end = text_off + text_size
        self.size = len(n.image)
        d = lambda k: n.dynamic.get(k, [0])[0]
        tables = []
        dyn = n.mod0 + struct.unpack_from("<i", n.image, n.mod0 + 4)[0]
        end = dyn
        while struct.unpack_from("<q", n.image, end)[0] != 0:
            end += 16
        tables.append((dyn, end + 16))
        for start, size in (("RELA", "RELASZ"), ("JMPREL", "PLTRELSZ"), ("RELR", "RELRSZ")):
            if d(start) and d(size):
                tables.append((d(start), d(start) + d(size)))
        if d("SYMTAB") and d("STRTAB") > d("SYMTAB"):
            tables.append((d("SYMTAB"), d("STRTAB")))
        if d("STRTAB") and d("STRSZ"):
            tables.append((d("STRTAB"), d("STRTAB") + d("STRSZ")))
        self.tables = tables
        self.bound = {r["offset"]: r["type"] for r in n.relocs}
        # (where else code is entered: unwind starts, function symbols, pointers the dynamic linker makes: hooked_returns)
        self.starts = set(getattr(n, "eh_funcs", ()))
        self.starts |= {s["value"] for s in getattr(n, "symbols", ()) if s.get("defined") and s.get("type") == "func"}
        self.starts |= {r["addend"] for r in n.relocs if r["type"] == "RELATIVE" and r.get("addend") is not None}
        # (and as the lift's own entries, nx_image._entries: ABS64 pointers into main, DT_INIT / DT_FINI)
        here = {s["name"]: s["value"] for s in getattr(n, "symbols", ()) if s.get("defined") and s.get("name")}
        self.starts |= {(here[r["sym"]] if r.get("sym") else 0) + (r.get("addend") or 0) for r in n.relocs
                        if r["type"] == "ABS64" and (not r.get("sym") or r["sym"] in here)}
        self.starts |= {n.dynamic[k][0] for k in ("INIT", "FINI") if k in n.dynamic}

    def classify(self, writes):
        """(kind, note, {offset: byte}): code / data (what stays: bytes that differ from main's), empty, or unsupported"""
        keep = {}
        relocated = 0
        for off in sorted(writes):
            if not 0 <= off < self.size:
                return "unsupported", "it writes outside the game's code module at main+%X" % off, {}
            if any(a <= off < b for a, b in self.tables):
                return "unsupported", "it writes the dynamic linker's tables at main+%X" % off, {}
            word = next((w for w in range(off - 7, off + 1) if w in self.bound), None)
            if word is not None and self.bound[word] == "JUMP_SLOT":
                return "unsupported", "it writes a function pointer the dynamic linker binds at main+%X" % word, {}
            if word is not None:
                # (a word the dynamic linker relocates: left out, and the file's note says so. With an explicit addend the
                # linker writes over the word, as on the console. A DT_RELR word is different there: its addend is the word
                # itself, so the console would take the patched bytes; here nso2.py has read the addend from the file
                # before the patch, and the lift relocates from that)
                relocated += self.image[off] != writes[off]
                continue
            if self.image[off] != writes[off]:
                keep[off] = writes[off]
        note = "%d byte%s in words the dynamic linker relocates left out" % (relocated, "" if relocated == 1 else "s") if relocated else ""
        if not keep:
            return "empty", note, {}
        return ("code" if any(o < self.code_end for o in keep) else "data"), note, keep


def parse_file(main, path, raw):
    """{offset: byte} of one patch file as written, or None when it is for another version; ValueError when it cannot be read"""
    if path.lower().endswith(".ips"):
        if not same_build(os.path.splitext(os.path.basename(path))[0], main.build_id):
            return None
        return parse_ips(raw, main.size)
    bid, writes = parse_pchtxt(raw.decode("utf-8-sig", errors="replace"))
    if bid is None or not same_build(bid, main.build_id):
        return None
    return writes


def classify_file(main, path, raw):
    """(kind, note, writes) of one patch file: other (another version), empty, unsupported, code or data"""
    try:
        writes = parse_file(main, path, raw)
        if writes is None:
            return "other", "", {}
        return main.classify(writes)
    except ValueError as e:
        return "unsupported", str(e), {}


# ---- a hook entered with BL that goes back with B
#
# The lift makes BL a C call and RET a C return; a B to code that is no function start becomes a goto in the function it
# is in. A mod's hook is often entered with `bl hook` written over one of the game's instructions and goes back with
# `b <the call's next instruction>` (its own calls have used up x30). On the console that B is a return. Translated, the
# hook's C function goes on into the rest of the caller, epilogue included, and then returns into the caller, which runs
# its rest a second time with its frame already gone: a crash a few calls up.
#
# Where it is safe, such a B is written as RET before the lift: when the hook's code (what is reached from the call's
# target by falling through and by branches, up to its returns, up to the call's next instruction) was all written by the
# patches and is entered from that one call and from nowhere else. Then the B goes exactly where a return goes, whatever
# x30 holds, and the guest's registers and stack are the same either way. Otherwise the B stays and the file's note says
# the mod may not run as on the console: the routine is entered from elsewhere too (another call, a branch, a pointer, an
# unwind start, an ADR, code above it falling into it), it runs the game's own code on its way back, or the way back is a
# conditional branch (A64 has no conditional return).

RET = 0xD65F03C0
WALK_LIMIT = 4096   # (instructions: a hook's routine is small; a longer walk has left the hook)


def _sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def branch(w, pc):
    """(kind, target) of a direct branch: b, bl or cond (B.cond, CBZ/CBNZ, TBZ/TBNZ); None otherwise"""
    if (w & 0xFC000000) == 0x14000000:
        return "b", pc + 4 * _sx(w & 0x3FFFFFF, 26)
    if (w & 0xFC000000) == 0x94000000:
        return "bl", pc + 4 * _sx(w & 0x3FFFFFF, 26)
    if (w & 0xFF000010) == 0x54000000 or (w & 0x7E000000) == 0x34000000:
        return "cond", pc + 4 * _sx((w >> 5) & 0x7FFFF, 19)
    if (w & 0x7E000000) == 0x36000000:
        return "cond", pc + 4 * _sx((w >> 5) & 0x3FFF, 14)
    return None


def ends_block(w):
    """RET, BR (and their pointer-authenticated forms) and UDF: nothing after them runs"""
    return (w & 0xFFFFFC1F) in (0xD65F0000, 0xD61F0000) or w in (0xD65F0BFF, 0xD65F0FFF) \
        or (w & 0xFFFFF81F) == 0xD61F081F or (w & 0xFFFFF800) == 0xD71F0800 or w >> 16 == 0


def falls_through(w, pc):
    """True when the instruction at pc can go on to the next one (a BL does, when its callee returns)"""
    k = branch(w, pc)
    return not ends_block(w) and not (k and k[0] == "b")


def hook_routine(word, start, back, lo, hi):
    """(body, Bs back, conditional branches back) of the code reached from start without passing back; None when the walk
    leaves the code [lo, hi) or passes WALK_LIMIT instructions"""
    body, bs, conds, todo = set(), [], [], [start]
    while todo:
        pc = todo.pop()
        while pc not in body:
            if not lo <= pc < hi or len(body) >= WALK_LIMIT:
                return None
            body.add(pc)
            w = word(pc)
            k = branch(w, pc)
            if k and k[0] == "b":
                if k[1] == back:
                    bs.append(pc)
                else:
                    todo.append(k[1])
                break
            if k and k[0] == "cond":
                if k[1] == back:
                    conds.append(pc)
                else:
                    todo.append(k[1])
            elif ends_block(w):
                break
            pc += 4
    return body, bs, conds


def _code_refs(image, end):
    """The direct branches of [0, end) as (sources, targets, is a BL), and the addresses ADR / ADRP+ADD form there"""
    import numpy as np
    import adr_entries
    w = np.frombuffer(bytes(image[:end & ~3]), dtype="<u4").astype(np.int64)
    pcs = 4 * np.arange(len(w), dtype=np.int64)
    b26 = (w & 0x7C000000) == 0x14000000
    c19 = ((w & 0xFF000010) == 0x54000000) | ((w & 0x7E000000) == 0x34000000)
    t14 = (w & 0x7E000000) == 0x36000000
    imm = np.where(b26, w & 0x3FFFFFF, np.where(c19, (w >> 5) & 0x7FFFF, (w >> 5) & 0x3FFF))
    bits = np.where(b26, 26, np.where(c19, 19, 14))
    imm = np.where(imm & (1 << (bits - 1)), imm - (1 << bits), imm)
    hit = b26 | c19 | t14
    meta = {"base": 0, "modules": [{"segments": [{"name": ".text", "addr": 0, "size": end & ~3}]}]}
    adr = adr_entries.code_address_refs(bytes(image[:end & ~3]), meta)
    return pcs[hit], (pcs + 4 * imm)[hit], ((w & 0xFC000000) == 0x94000000)[hit], adr


def hooked_returns(main, image, patched):
    """[(call, B or conditional branch, why it stays: "" when it can be a return)] for the hook routines of the patched image:
    entered by a BL the patches wrote, at code they wrote, going back to the call's next instruction. image: main's image
    with every patch applied; patched: the offsets written"""
    words = {o & ~3 for o in patched}
    word = lambda pc: struct.unpack_from("<I", image, pc)[0]
    end = main.code_end
    calls = []
    for pc in sorted(words):
        if pc + 4 <= end:
            k = branch(word(pc), pc)
            if k and k[0] == "bl" and k[1] in words and 0 <= k[1] < end:
                calls.append((pc, k[1]))
    found = []
    for call, target in calls:
        walk = hook_routine(word, target, call + 4, 0, end)
        if walk is None or not (walk[1] or walk[2]):
            continue
        found.append((call, target, walk))
    if not found:
        return []
    import numpy as np
    src, dst, is_bl, adr = _code_refs(image, end)
    out = []
    for call, target, (body, bs, conds) in found:
        into = np.isin(dst, np.fromiter(body, np.int64, len(body)))
        foreign = [(int(s), int(t), bool(l)) for s, t, l in zip(src[into], dst[into], is_bl[into])
                   if not (int(s) == call and int(t) == target) and (bool(l) or int(s) not in body)]
        falls_in = [p for p in body if p - 4 not in body and p >= 4 and falls_through(word(p - 4), p - 4)]
        why = ("its routine runs code the patches did not write" if not body <= words else
               "its routine is entered from elsewhere too" if foreign or falls_in or body & main.starts or body & adr else "")
        out += [(call, b, why) for b in sorted(bs)] + [(call, c, "the way back is conditional") for c in sorted(conds)]
    return out


def make_returns(main, files, log=print):
    """hooked_returns over the files that apply, in the list's order: each safe B written as RET in the writes of the file
    that wrote it, and every such branch named in that file's note"""
    image = bytearray(main.image)
    owner = {}
    use = [f for f in files if f["kind"] in ("code", "data")]
    for i, f in enumerate(use):
        for off, b in f["writes"]:
            image[off] = b
            owner[off] = i
    if not owner:
        return 0
    made = 0
    notes = {}
    for call, at, why in hooked_returns(main, image, owner):
        by = max(owner.get(at + i, -1) for i in range(4))
        if by < 0:   # (the way back is the game's own code: said in the call's file)
            by = max(owner.get(call + i, -1) for i in range(4))
        f = use[by]
        if not why:
            w = dict(map(tuple, f["writes"]))
            w.update((at + i, b) for i, b in enumerate(struct.pack("<I", RET)))
            f["writes"] = [[o, w[o]] for o in sorted(w)]
            made += 1
            notes.setdefault(id(f), (f, []))[1].append("the branch at main+%X back to the call at main+%X made a return"
                                                         % (at, call))
        else:
            notes.setdefault(id(f), (f, []))[1].append(
                "the branch at main+%X goes back to the call at main+%X and %s: left as it is, it may not run as on the "
                "console" % (at, call, why))
    for f, lines in notes.values():
        f["note"] = "; ".join(([f["note"]] if f["note"] else []) + lines)
        for line in lines:
            log("exefs: %s/exefs/%s: %s" % (f["mod"], f["file"], line))
    return made


# ---- two files that write one place differently
#
# The file lower in the list wins a byte (as two mods' RomFS files: the lower one's is used), and it wins it also where
# it writes the game's own byte back over a higher file's: Main.classify leaves out the bytes a file writes that equal the
# game's, so such a byte is put back into the lower file's writes here. Each place two files write differently is named
# in the build's log and in both files' notes (exefs_patches.txt), where the Mods tab can show it.

def ranges(offsets, gap=1):
    """[(first, last)] of the runs of offsets, an offset at most gap after the last one going on its run"""
    out = []
    for o in sorted(offsets):
        if out and o <= out[-1][1] + gap:
            out[-1][1] = o
        else:
            out.append([o, o])
    return [tuple(r) for r in out]


def where(offsets, most=3):
    """main+X-Y, ... for the runs of offsets, the first few; a run goes on over up to 3 bytes the two write alike (within an
    instruction)"""
    rs = ranges(offsets, gap=4)
    text = ", ".join("main+%X" % a if a == b else "main+%X-%X" % (a, b) for a, b in rs[:most])
    return text + (" and %d more places" % (len(rs) - most) if len(rs) > most else "")


def overlaps(main, files, written, log=print):
    """Where files that apply write one place differently: the lower file wins, the game's own bytes it writes included
    (put into its writes), and both files' notes say so. written: each file's {offset: byte} as the file has them (None
    for a file that does not apply). [(higher file, lower file, offsets taken)]"""
    value, last = {}, {}
    taken = {}
    back = {}
    for j, f in enumerate(files):
        full = written[j]
        if f["kind"] not in ("code", "data", "empty") or not full:
            continue
        keep = {o for o, _ in f["writes"]}
        for off in sorted(full):
            byte = full[off]
            if off not in keep and (not 0 <= off < len(main.image) or main.image[off] != byte):
                continue   # (a relocated word's byte, left out as the file's note says)
            i = last.get(off)
            if i is not None and value[off] != byte:
                taken.setdefault((i, j), set()).add(off)
                if off not in keep:
                    back.setdefault(j, {})[off] = byte
            value[off], last[off] = byte, j
    for j, bytes_back in back.items():
        f = files[j]
        w = dict(map(tuple, f["writes"]))
        w.update(bytes_back)
        f["writes"] = [[o, w[o]] for o in sorted(w)]
        if f["kind"] == "empty":
            f["kind"] = "code" if any(o < main.code_end for o in w) else "data"
    out, said = [], {}
    # (a file's clash notes go ahead of its other notes: the Mods tab's line is short, and the clash is what a player needs)
    add = lambda f, text: said.setdefault(id(f), (f, []))[1].append(text)
    for (i, j), offs in sorted(taken.items()):
        hi, lo = files[i], files[j]
        name = lambda f, other: f["mod"] if f["mod"] != other["mod"] else f["file"]
        at = where(offs)
        n, are = len(offs), "is" if len(offs) == 1 else "are"
        # (a mod with a switch is in the list when it is off too: nx2/exefs_switch.py)
        add(hi, "%d of its bytes %s taken by %s lower in the list%s (%s)" % (
            n, are, name(lo, hi), " while that mod is on" if lo.get("switch") is not None and lo["mod"] != hi["mod"] else "", at))
        add(lo, "%d of its bytes %s written differently by %s higher in the list; this one's are used (%s)"
            % (n, are, name(hi, lo), at))
        log("exefs: %s/exefs/%s and %s/exefs/%s write %d byte%s differently (%s): the lower one's are used, %s"
            % (hi["mod"], hi["file"], lo["mod"], lo["file"], n, "" if n == 1 else "s", at, lo["mod"]))
        out.append((i, j, offs))
        # (a switched mod's file and one of a mod built in for good: the game writes their bytes in this order whichever
        # comes first in its list then, so the built-in file's line says which switch it meets and on which side: "over"
        # (it is lower, its bytes win) or "under" (the switch's win while it is on). host/mods.c switch_order tells a list
        # that has them the other way round, and that it waits for a build)
        if (hi.get("switch") is None) != (lo.get("switch") is None) and hi["mod"] != lo["mod"]:
            fixed, other, side = (lo, hi, "over") if lo.get("switch") is None else (hi, lo, "under")
            if fixed["kind"] in ("code", "data") and [side, other["switch"]] not in fixed.setdefault("order", []):
                fixed["order"].append([side, other["switch"]])
    for f, lines in said.values():
        f["note"] = "; ".join(lines + ([f["note"]] if f["note"] else []))
    return out


UNNAMED = ("its folder's name or a code file's name is not UTF-8 text or holds a tab or a line break: it cannot be accepted "
           "(rename it)")


def mods_in_order(game, user=None, mods=None, said=None):
    """The mods as the build takes them, one rule for the patch files and the code modules (nx2/exefs_modules.py):
    ([(name, path, on)] in the list's order, {name: why its code is left out}). The list is list_file's (user, mods: as
    collect has them), read by ordered; a mod whose code (code_hash: its patch files and code modules) is not the one its
    entry in the trust file (read_trust: never mods.json's "accepted") keeps is in the dict whatever its switch, but for
    the migration (taken_before), as in the game.
    Which list was read, and why, is appended to said: the callers say it when a mod has the files they take"""
    said = [] if said is None else said
    root = mods_root(game)
    listed = list_file(game, user, None, said.append, mods)
    old, beside = os.path.join(game, OLD_LIST_NAME), os.path.join(game, LIST_NAME)
    # (a settings file of the run's own, or the list given: the game folder's lists are not read, as the game started with
    # HOS_MODS_LIST carries nothing into it)
    if os.environ.get("HOS_OPTIONS_FILE") or mods:
        old = beside = None
    elif os.path.normcase(os.path.abspath(beside)) == os.path.normcase(os.path.abspath(listed)):
        beside = None   # (the list is the game folder's)
    listing = {}   # (ordered's: "" when mods.json is not a list; its "accepted" are no acceptance)
    mods = ordered(find_mods(root), listed, old, said.append, beside, listing)
    accepted, trust_bad = read_trust(listed, said.append, game)   # (the trust file's alone, which the confined game cannot write)
    bad = listing.pop("", False) or trust_bad
    # (a mod's code is taken only as the player accepted it, on or off: else its files are left out, "unaccepted")
    asks = {}
    for name, path, on in mods:
        if not listable(name):   # (its acceptance cannot be kept in mods.json, nor its lines in exefs_patches.txt)
            if code_files(path):
                asks[name] = UNNAMED
            continue
        names = code_files(path)
        if not names:
            continue
        if not all(listable(n) for n in names):   # (code_hash's "unnamed": nothing is read)
            asks[name] = UNNAMED
            continue
        acc = accepted.get("local/" + name)
        if acc is None:   # (never accepted: its files are read only for the migration, from a list of a build before)
            if not bad and taken_before(game, name, path) and code_hash(path).startswith("sha256:"):
                said.append("exefs: %s: its code is in the game already (the last build applied these patch files, before "
                            "mods asked first): taken as accepted; the game keeps it in %s at its next start"
                            % (name, trust_file(listed, game)))
            else:
                asks[name] = "not accepted yet: the Mods tab asks first"
            continue
        h = code_hash(path)   # (read once, bounded: code_bytes; collect builds in the same bytes)
        if h.startswith("sha256:") and acc == h:
            continue
        asks[name] = ("a code file cannot be read, or is over %d MB" % (CODE_FILE_MAX >> 20) if not h.startswith("sha256:") else
                      "not accepted yet: its code changed since it was accepted, and the Mods tab asks again")
    return mods, asks


# ---- a write where Longshot itself hooks the game's code
#
# Widescreen, the field of view and the upscalers' camera jitter put Longshot's own C after some of the game's
# instructions: the hook sites of PORT_SITES (host/game/sites.toml), found by their signature's words in
# the code as the lift translates it, after the mods' patches. A word a mod's patch changed would stop the site resolving.
# Modding API spec 8.4: a patch must not break the engine, and it is the mod's fault, so that mod is refused whole
# (every file and module of it "unsupported+hooked": none of its bytes are applied, the notes and the build's log name the
# place, the hook and the file; the game holds the mod back whole) and Longshot's hook stays. A file that writes another
# site of the table is refused alone (refuse_site_clashes, after this); Longshot's other changes to the game's code
# (nx2/oot_patches.py) match the translated C's text and have no list of addresses: a patch there is not found here.
PORT_SITES = (("wide.", "widescreen"), ("ui.", "widescreen"), ("camera.lens", "the field of view"),
              ("jitter.", "the upscalers' camera jitter"))


def port_sites(main):
    """[(main offset, the original bytes, what)]: the code the hook sites of PORT_SITES need as main ships it (their
    signatures' words, guards and hook points: nx2/hooks.py guarded), a run of words a row, what naming the feature and
    the site. A site main's code does not hold once (another game version) has none: the lift reports it, not a mod"""
    cached = getattr(main, "_port_sites", None)
    if cached is not None:
        return cached
    import hooks
    out = []
    sites = [(s, what) for s in (hooks.load(main.build_id) or []) if s.kind == "code"
             for prefix, what in PORT_SITES if s.name == prefix or (prefix.endswith(".") and s.name.startswith(prefix))]
    if sites:
        code = bytes(main.image[:main.text_end])
        words = hooks.words_of(code)
        for s, what in sites:
            if s.signature is None:   # (found by an anchor or a fingerprint: only the lift finds it, nx2/hooks.py patch_clashes)
                continue
            hits = hooks.find(s.signature, words, 0)
            if len(hits) != 1:
                continue
            need = sorted(hooks.guarded(s, hits[0] // 4))
            runs = []
            for k in need:
                if runs and runs[-1][1] == k:
                    runs[-1][1] = k + 1
                else:
                    runs.append([k, k + 1])
            out += [(4 * a, code[4 * a:4 * b], "%s (the hook site %s)" % (what, s.name)) for a, b in runs]
    try:
        main._port_sites = out
    except AttributeError:
        pass
    return out


def port_hooks(main, files, log=print):
    """Modding API spec 8.4: a mod with a file that applies and changes a place Longshot hooks (on this game version: its
    bytes are the ones the hook looks for) is refused whole: every ExeFS file of it "unsupported", no writes, f["hooked"]
    (exefs_patches.txt's kind "unsupported+hooked", by which the game holds the mod back whole, its RomFS files and cheats
    too), each note naming the place, its hook and the file that writes it; its code modules likewise (hooked_mods, which
    nx2/exefs_modules.py collect takes). Longshot's hooks stay. Before the switches' plan and the passes over the files
    together (collect), so none of them sees the refused bytes. {mod: note}"""
    sites = [(o, b, what) for o, b, what in port_sites(main) if bytes(main.image[o:o + len(b)]) == b]
    refused = {}
    for f in files:
        if f["kind"] not in ("code", "data") or f["mod"] in refused:
            continue
        written = {o for o, _ in f["writes"]}
        hit = [(o, what) for o, b, what in sites if any(x in written for x in range(o, o + len(b)))]
        hit = [h for i, h in enumerate(hit) if h[1] not in [w for _, w in hit[:i]]]   # (a site once, at its first place hit)
        if not hit:
            continue
        o, what = hit[0]
        refused[f["mod"]] = ("its %s changes main+%X, where Longshot hooks the game's code for %s%s: the whole mod is left out, "
                             "Longshot's hook stays" % (f["file"], o, what, " (and %d more such place%s)" % (
                                 len(hit) - 1, "" if len(hit) == 2 else "s") if len(hit) > 1 else ""))
        log("exefs: %s: %s" % (f["mod"], refused[f["mod"]]))
    for f in files:
        if f["mod"] in refused:
            f["kind"], f["writes"], f["note"], f["hooked"] = "unsupported", [], refused[f["mod"]], True
    hooked_mods.clear()
    hooked_mods.update(refused)
    return refused


hooked_mods = {}   # (the mods port_hooks refused at the last collect: nx2/exefs_modules.py collect refuses their modules)


def collect(exefs, game, log=print, user=None, mods=None):
    """The patch files of the mods, each classified: [{mod, file, hash, kind, note, on, writes}] in the list's order (user: the
    user folder the game is started with, when the build is told; mods: the mods.json itself, make_game.py --mods: list_file)"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import kit  # noqa: F401  (a64-kit on the path)
    import nso2  # noqa: F401  (DT_RELR)
    import nso
    said = []   # (which list, and why: said when a mod has patch files)
    _read.clear()   # (a build's reads start here: nx2/exefs_modules.py collect, after it, takes the same bytes)
    hooked_mods.clear()
    mods, asks = mods_in_order(game, user, mods, said)
    files = [(name, path, on, f) for name, path, on in mods for f in patch_files(path)]
    for line in said if files else ():
        log(line)
    if not files:
        return []
    main = Main(nso.Nso(os.path.join(exefs, "main")))
    import exefs_switch
    out, raws, written = [], [], []
    for name, path, on, f in files:
        # (a mod that is off too: its patches are built in behind its switch, or left out as before: exefs_switch.plan; a mod
        # whose code was not accepted is left out, on or off: phase B's rule, so it is never built in nor switched. Its files
        # are not read at all (listed without their FNV-1a); an accepted mod's are the bytes its hash was made of, bounded)
        raw = None if name in asks else code_bytes(os.path.join(patch_dir(path), f))
        if name in asks:
            kind, note, writes = "unaccepted", asks[name], {}
        elif raw is None:   # (gone or grown past CODE_FILE_MAX since its mod's hash was made)
            kind, note, writes = "unsupported", "it cannot be read now, or is over %d MB" % (CODE_FILE_MAX >> 20), {}
        else:
            kind, note, writes = classify_file(main, f, raw)
        out.append({"mod": name, "file": f, "hash": "%08x" % fnv32(raw) if raw is not None else "", "kind": kind, "note": note,
                    "on": on, "switch": None, "writes": [[o, writes[o]] for o in sorted(writes)]})
        raws.append(raw)
    port_hooks(main, out, log)   # (a file that writes where Longshot hooks: refused before anything else sees its bytes)
    refuse_site_clashes(main, out)   # (longshot: a file that would stop a hook site of the build's table resolving)
    sites = [(o, len(b)) for o, b, _ in port_sites(main) if bytes(main.image[o:o + len(b)]) == b]
    parsed = [parse_file(main, f["file"], raw) if f["kind"] in ("code", "data", "empty") else None for f, raw in zip(out, raws)]
    # (which mods are switches is settled first, on copies: a switched mod must not decide how another one's hook goes back,
    # exefs_switch.entangled; those that would are barred and the plan made again, until none is)
    import copy
    quiet = lambda *_: None
    # (a mod with a code module (exefs/subsdk*, nx2/exefs_modules.py) is no switch: the module is built in only with its mod on
    # at the build, and once in it starts with the game whatever a switch says. Switched off, its stubs would be off and its
    # start-up still run; built while off and switched on, its stubs would call a module that is not there. So such a mod is
    # built in or left out whole as it is at the build, and its switch takes a build, as the Mods tab says (its files' note))
    import exefs_modules
    barred = {}
    for name, path, on in mods:
        found = [] if name in asks else exefs_modules.module_files(path)[0]
        if found:
            barred[name] = ("it has a code module (exefs/%s): a module starts with the game whatever its mod's switch says"
                            % found[0])
    while True:
        trial = copy.deepcopy(out)
        exefs_switch.plan(main, trial, sites, quiet, barred)
        overlaps(main, trial, [w if f["kind"] in ("code", "data", "empty") else None for f, w in zip(trial, parsed)], quiet)
        more = exefs_switch.entangled(main, trial)
        if not more:
            break
        barred.update(more)
    exefs_switch.plan(main, out, sites, log, barred)
    for f, w in zip(out, parsed):
        written.append(w if f["kind"] in ("code", "data", "empty") else None)
        log("exefs: %-11s %s/exefs/%s%s" % (f["kind"], f["mod"], f["file"], (" (%s)" % f["note"]) if f["note"] else
                                            (" (%d bytes)" % len(f["writes"])) if f["writes"] else ""))
    # (overlaps first: it puts back the lower file's bytes, and may make an empty file code, which
    # make_returns must see; and it compares each file's own parse, not the RETs make_returns writes)
    overlaps(main, out, written, log)
    make_returns(main, out, log)
    return out


def refuse_site_clashes(main, files):
    """(longshot) A code or data file that changes the code a hook site of the build's table is found by or hooked at, or
    makes its signature match a second place, is refused: kind "refused", the note naming the site (nx2/hooks.py
    patch_clashes, each file against the code as shipped). The site is the engine's: without this the lift would stop.
    Returns the refused files' indexes"""
    import hooks
    code = bytes(main.image[:main.text_end])   # (from main's image offset 0, the writes' own offsets: its code and before)
    clashes = hooks.patch_clashes(main.build_id, code, 0, [f["writes"] if f["kind"] in ("code", "data") else [] for f in files])
    for i, site, why in clashes:
        if files[i]["kind"] != "refused":
            files[i]["kind"], files[i]["note"] = "refused", "%s: it would stop the game's hook site %s (docs/dev/reference/hooks.md)" % (why, site)
    return sorted({i for i, _, _ in clashes})


def applied(files):
    """{offset: byte} that apply() writes into main: the code and data files' writes, in the list's order, the later winning"""
    out = {}
    for f in files:
        if f["kind"] in ("code", "data"):
            out.update((o, b) for o, b in f["writes"])
    return out


def bytes_key(files):
    """The SHA-1 of what the lift applies (applied): the lift's output depends on these bytes and on nothing else in the files'
    list (mods' and files' names, notes, files that are off or for another version), so a renamed mod folder or a switched mod
    that changes nothing keeps the translation. Two lists that apply other bytes have other keys; "exefs-bytes-1" first, so it
    never equals another key's form"""
    import hashlib
    if any(f.get("switch") is not None for f in files):
        # (with switches, nx2/exefs_switch.py: the lift also depends on which switch wrote a byte, and on the order of the
        # writers of a byte a switch writes. Not on whether a switched mod is on, nor on the list's order of mods that do not
        # meet: the plan numbers the switches by what they write, so another list of the same mods (another profile, a mod
        # switched, mods moved that do not overlap) keeps the translation (Modding API spec 5.4). A switch the lift builds in
        # for good is built in as its mod is at that build: exefs_switch.rebuilt_for finds one switched since. Still no names)
        import collections
        h = hashlib.sha1(b"exefs-switch-2\0", usedforsecurity=False)
        code = [f for f in files if f["kind"] in ("code", "data")]
        for f in sorted((f for f in code if f.get("switch") is not None), key=lambda f: f["switch"]):   # (stable: a mod's files
            h.update(struct.pack("<HI", f["switch"], len(f["writes"])))                                # in their order)
            for o, b in f["writes"]:
                h.update(struct.pack("<IB", o, b))
        fixed = applied([f for f in code if f.get("switch") is None])   # (the mods that are no switch: built in as they are)
        h.update(struct.pack("<I", len(fixed)))
        for o, b in sorted(fixed.items()):
            h.update(struct.pack("<IB", o, b))
        writers = collections.defaultdict(list)
        for f in code:
            for o, b in f["writes"]:
                writers[o].append((-1 if f.get("switch") is None else f["switch"], b))
        for o in sorted(writers):   # (a byte several files write and a switch among them: their order, the list's)
            w = writers[o]
            if len(w) > 1 and any(k >= 0 for k, _ in w):
                h.update(struct.pack("<IH", o, len(w)))
                for k, b in w:
                    h.update(struct.pack("<hB", k, b))
        return h.hexdigest()
    h = hashlib.sha1(b"exefs-bytes-1\0", usedforsecurity=False)
    for o, b in sorted(applied(files).items()):
        h.update(struct.pack("<IB", o, b))
    return h.hexdigest()


def lift_env(files, path):
    """(nx2/make_game.py) the lift's environment for these files: the JSON at path that apply() reads, and its key
    ($OOT_EXEFS_PATCHES_SHA1, in the lift's key): {} when none applies (no file, as a build without mods)"""
    if not applied(files):
        if os.path.exists(path):
            os.remove(path)
        return {}
    with open(path, "w", encoding="utf-8") as o:
        json.dump(files, o)
    return {ENV: path, ENV + "_SHA1": bytes_key(files)}


def write_list(files, path, log=print):
    """exefs_patches.txt in the game folder: what the build applied, a line a file (host/mods.c exefs_status); a mod's files
    that were left out as its code was not accepted too ("unaccepted", the note says why). Its first line starts with
    LIST_HEADER and the format's number: the game takes no mod's code unasked from such a list (the migration, taken_before).
    A file whose mod's name or own name is not listable has no line (a tab or a line break in it would make fields or a line
    of its own, which the game would read as another mod's): a comment line counts them, and the build's log names them.
    A note's tabs and line breaks are spaces"""
    lines = ["%s%d: the mods' ExeFS patch files and code modules this game was built with (nx2/exefs_patches.py): mod, file, "
             "FNV-1a of its bytes, kind, note" % (LIST_HEADER, LIST_FORMAT)]
    unnamed = [f for f in files if not (listable(f["mod"]) and listable(f["file"]))]
    for f in unnamed:
        log("exefs: %r/exefs/%r: not listed in exefs_patches.txt: its mod's or its own name is not UTF-8 text or holds a tab or "
            "a line break" % (f["mod"], f["file"]))
    if unnamed:
        lines.append("# %d file%s left out of this list: a name that is not UTF-8 text or holds a tab or a line break"
                     % (len(unnamed), "" if len(unnamed) == 1 else "s"))
    files = [f for f in files if not any(f is u for u in unnamed)]
    # (kind+switch<n>: the file's mod is switched at a start, nx2/exefs_switch.py, n its number in the plan: host/mods.c
    # takes which file is of which switch from here, so a file saved again or renamed is known at the next build though
    # the translated game is kept. Such a mod is listed when it is off too; a mod whose code is not accepted is listed too)
    # (+over<n> / +under<n>: a file of a mod built in for good that writes bytes switch n writes differently, lower in the
    # list than that switch's mod (its bytes win) or higher (overlaps; host/mods.c switch_order))
    lines += ["%s\t%s\t%s\t%s%s%s%s\t%s" % (f["mod"], f["file"], f["hash"], f["kind"], "+hooked" if f.get("hooked") else "",
                                          "+switch%d" % f["switch"] if f.get("switch") is not None else "",
                                          "".join("+%s%d" % (side, n) for side, n in sorted(f.get("order", ()))),
                                          re.sub("[\t\r\n]", " ", f["note"]))
              for f in files if f["on"] or f["kind"] == "unaccepted" or f.get("switch") is not None]
    with open(path, "w", encoding="utf-8", newline="\n") as o:
        o.write("\n".join(lines) + "\n")


def apply(modules, path=None, log=print):
    """nx2/image.py, before main is relocated: the writes of the code and data files in the JSON at path (or $OOT_EXEFS_PATCHES)
    into main's image, the later file winning; the padding after main's code a cave was written into becomes code"""
    path = path or os.environ.get(ENV)
    if not path:
        return 0
    with open(path, encoding="utf-8") as src:
        files = json.load(src)
    main = next((m for m in modules if m.name == "main"), None)
    if main is None:
        return 0
    n = 0
    cave_end = 0
    text_off, text_size, text_name = main.segments[0]
    rodata = main.segments[1][0]
    main.exefs_files, main.exefs_game = files, {}   # (nx2/exefs_switch.py: the files, and the game's own byte of each place)
    for f in files:
        if f["kind"] not in ("code", "data"):
            continue
        for off, b in f["writes"]:
            if off >= len(main.image):
                raise SystemExit("exefs: %s/%s writes past main's image" % (f["mod"], f["file"]))
            main.exefs_game.setdefault(off, main.image[off])
            main.image[off] = b
            n += 1
            if text_off + text_size <= off < rodata:
                cave_end = max(cave_end, (off + 4) & ~3)
    if cave_end:
        main.segments[0] = (text_off, cave_end - text_off, text_name)
        log("exefs: main's code reaches %#x now (a code cave)" % cave_end)
    log("exefs: %d bytes of main patched by %d files" % (n, sum(f["kind"] in ("code", "data") for f in files)))
    return n


def main_cli():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--exefs", required=True)
    p.add_argument("--game", required=True, help="the game folder (its mods folder; mods.json when the game is started by itself)")
    p.add_argument("--user", help="the user folder the game is started with (the launcher's --user): where mods.json is")
    p.add_argument("--mods", help="the mods.json to read the order and the switches from (ahead of --user)")
    p.add_argument("--out", help="the JSON the lift applies")
    p.add_argument("--list", help="exefs_patches.txt")
    a = p.parse_args()
    files = collect(a.exefs, a.game, user=a.user, mods=a.mods)
    if a.out:
        with open(a.out, "w", encoding="utf-8") as o:
            json.dump(files, o)
    if a.list:
        write_list(files, a.list)


if __name__ == "__main__":
    main_cli()
