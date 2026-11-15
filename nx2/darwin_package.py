"""Inspect and relocate the exact macOS dependency closure; never load a library.

Only target Mach-O slices with a declared macOS deployment floor are admitted.
System SDK libraries stay on the system. All other dylibs are copied by value,
rewritten and ad-hoc signed in owned staging storage before replacing an output.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import struct
import subprocess
import tempfile

MINIMUM_OS = "14.4"
MANIFEST = "longshot-macos.json"
CPU = {"arm64": 0x100000c, "x86_64": 0x1000007}
LOAD_DYLIB = {0xc, 0x80000018, 0x20, 0x8000001f, 0x80000023}
# The Vulkan loader's driver manifests, beside the executable: host/posix/darwin_vulkan.h HOS_DARWIN_VK_*_ICD names them, and
# the game points VK_DRIVER_FILES at the one it chose. {manifest: (driver library, is_portability_driver)}
ICD_MANIFESTS = {"vulkan_kosmickrisp_icd.json": ("libvulkan_kosmickrisp.dylib", False),
                 "vulkan_moltenvk_icd.json": ("libMoltenVK.dylib", True)}
ICD_API_VERSION = "1.4.0"  # (the upstream manifests': LunarG SDK 1.4.363.1 icd.d; MoltenVK_icd.json of 1.4.2 and main 5189f8de)
RUNTIME_NAMES = ("libSDL2-2.0.0.dylib", "libSDL3.0.dylib", "libSDL3.dylib", "libMoltenVK.dylib", "libvulkan.1.dylib",
                 "libvulkan_kosmickrisp.dylib") + tuple(ICD_MANIFESTS)
# The flat (dynamic-lookup) imports one input may keep, by name, where the strict two-level contract (_import) refuses every
# other. KosmicKrisp (LunarG SDK 1.4.363.1's libvulkan_kosmickrisp.dylib, Mesa) is linked -undefined dynamic_lookup: Mesa's
# generated dispatch tables are weak references to its own entrypoints (kk_, wsi_, vk_common_, vk_cmd_enqueue_ and
# vk_cmd_enqueue_unless_primary_; null where a driver leaves one out), and its colour spaces come from CoreGraphics, which the
# QuartzCore it loads loads. Those, and nothing else, not even a strong Mesa entrypoint.
_KOSMICKRISP_WEAK = re.compile(r"_(?:kk|wsi|vk_common|vk_cmd_enqueue|vk_cmd_enqueue_unless_primary)_[A-Za-z0-9]+")
_KOSMICKRISP_COREGRAPHICS = re.compile(r"_k?CGColorSpace[A-Za-z0-9_]+")
FLAT_IMPORTS = {"kosmickrisp": lambda symbol, weak: bool(_KOSMICKRISP_COREGRAPHICS.fullmatch(symbol) or
                                                         (weak and _KOSMICKRISP_WEAK.fullmatch(symbol)))}
# Load commands whose file data is in a linkedit_data_command (dataoff, datasize).
LINKEDIT_DATA = {0x1d, 0x1e, 0x26, 0x29, 0x2b, 0x2e, 0x36, 0x37, 0x38, 0x3a, 0x80000033, 0x80000034}
# Load commands that own no file range outside themselves.
NO_FILE_DATA = {0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xa, 0xc, 0xd, 0xe, 0xf, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x17,
                0x80000018, 0x1a, 0x1b, 0x8000001c, 0x8000001f, 0x20, 0x80000023, 0x24, 0x25, 0x27, 0x80000028, 0x2a,
                0x2d, 0x2f, 0x30, 0x32, 0x39}
ZEROFILL = {0x1, 0xc, 0x12}  # S_ZEROFILL, S_GB_ZEROFILL, S_THREAD_LOCAL_ZEROFILL sections have no file bytes
AR_PADDING = 8  # Apple ar pads a Mach-O member's payload with up to 7 newlines inside the member size


class DependencyError(ValueError):
    pass


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while data := f.read(1 << 20):
            h.update(data)
    return h.hexdigest()


def version(value):
    try:
        parts = tuple(int(x) for x in value.split("."))
        if not 1 <= len(parts) <= 3 or any(x < 0 for x in parts):
            raise ValueError
        return parts + (0,) * (3 - len(parts))
    except (ValueError, AttributeError):
        raise DependencyError("invalid macOS version: %r" % value) from None


def _packed_version(value):
    return "%d.%d.%d" % (value >> 16, (value >> 8) & 255, value & 255)


def _read(f, offset, count, end):
    if offset < 0 or count < 0 or offset + count > end:
        raise DependencyError("truncated Mach-O/archive metadata")
    f.seek(offset)
    data = f.read(count)
    if len(data) != count:
        raise DependencyError("truncated Mach-O/archive metadata")
    return data


def _name(command, offset):
    if not 8 <= offset < len(command) or b"\0" not in command[offset:]:
        raise DependencyError("invalid Mach-O load-command string")
    return command[offset:].split(b"\0", 1)[0].decode("utf-8")


def _payload_digest(f, start, length):
    h = hashlib.sha256()
    end = start + length
    while start < end:
        data = _read(f, start, min(1 << 20, end - start), end)
        h.update(data)
        start += len(data)
    return h.hexdigest()


def _decimal(field, label):
    """An ar header number: ASCII decimal digits, left-aligned and space-padded. No sign or other spelling."""
    text = field.rstrip(b" ")
    if not text or not text.isdigit():
        raise DependencyError("invalid archive %s: %r" % (label, field))
    return int(text)


def _file_ranges(cmd, data):
    """The (offset, size) file ranges a load command owns; None when its file layout is not known here."""
    if cmd == 0x19:  # LC_SEGMENT_64: segment contents, each section's contents and relocations
        ranges = [struct.unpack_from("<QQ", data, 40)]
        for i in range(struct.unpack_from("<I", data, 64)[0]):
            size, offset, _, reloff, nreloc, flags = struct.unpack_from("<QIIIII", data, 72 + i * 80 + 40)
            if flags & 0xff not in ZEROFILL:
                ranges.append((offset, size))
            ranges.append((reloff, nreloc * 8))
        return ranges
    if cmd == 0x2:  # LC_SYMTAB
        symoff, nsyms, stroff, strsize = struct.unpack_from("<4I", data, 8)
        return [(symoff, nsyms * 16), (stroff, strsize)]
    if cmd == 0xb:  # LC_DYSYMTAB: TOC, 64-bit module table, references, indirect symbols, relocations
        v = struct.unpack_from("<18I", data, 8)
        return [(v[6], v[7] * 8), (v[8], v[9] * 56), (v[10], v[11] * 4), (v[12], v[13] * 4), (v[14], v[15] * 8),
                (v[16], v[17] * 8)]
    if cmd in LINKEDIT_DATA or cmd in (0x3, 0x21, 0x2c):  # linkedit data, LC_SYMSEG, encryption ranges
        return [struct.unpack_from("<II", data, 8)]
    if cmd == 0x16:  # LC_TWOLEVEL_HINTS
        offset, hints = struct.unpack_from("<II", data, 8)
        return [(offset, hints * 4)]
    if cmd in (0x22, 0x80000022):  # LC_DYLD_INFO[_ONLY]: rebase, bind, weak-bind, lazy-bind and export data
        v = struct.unpack_from("<10I", data, 8)
        return list(zip(v[::2], v[1::2]))
    if cmd == 0x31:  # LC_NOTE
        return [struct.unpack_from("<QQ", data, 24)]
    return [] if cmd in NO_FILE_DATA else None


def _uleb(data, at):
    value = shift = 0
    while True:
        if at >= len(data):
            raise DependencyError("truncated Mach-O binding opcode")
        byte = data[at]
        at += 1
        value |= (byte & 0x7f) << shift
        if not byte & 0x80:
            return value, at
        shift += 7
        if shift > 63:
            raise DependencyError("oversized Mach-O binding number")


def _bind_stream(data, lazy=False, weak=False, flags=False):
    """(library ordinal, symbol) for every bind an LC_DYLD_INFO opcode stream performs; flags: and whether the symbol is a
    weak import (BIND_SYMBOL_FLAGS_WEAK_IMPORT: a missing symbol binds null), as a third item.

    In the lazy stream DONE ends one entry: like dyld it clears the symbol but keeps the library ordinal already set, so
    a later entry without its own SET_DYLIB binds through that ordinal. Weak binding coalesces by name and ignores
    ordinals; any ordinal a weak stream nevertheless sets is checked like the others."""
    binds, ordinal, symbol, at, weak_import = [], None if weak else 0, None, 0, False
    while at < len(data):
        opcode, immediate = data[at] & 0xf0, data[at] & 0x0f
        at += 1
        if opcode == 0x00:  # DONE
            if not lazy:
                break
            symbol = None
        elif opcode == 0x10:  # SET_DYLIB_ORDINAL_IMM
            ordinal = immediate
        elif opcode == 0x20:  # SET_DYLIB_ORDINAL_ULEB
            ordinal, at = _uleb(data, at)
        elif opcode == 0x30:  # SET_DYLIB_SPECIAL_IMM: 0 self, -1 main executable, -2 flat lookup, -3 weak lookup
            ordinal = immediate - 16 if immediate else 0
        elif opcode == 0x40:  # SET_SYMBOL_TRAILING_FLAGS_IMM
            name_end = data.find(b"\0", at)
            if name_end < 0:
                raise DependencyError("unterminated Mach-O bind symbol")
            symbol, at, weak_import = data[at:name_end].decode("utf-8"), name_end + 1, bool(immediate & 1)
        elif opcode == 0x50:  # SET_TYPE_IMM
            pass
        elif opcode in (0x60, 0x70, 0x80):  # SET_ADDEND_SLEB, SET_SEGMENT_AND_OFFSET_ULEB, ADD_ADDR_ULEB
            _, at = _uleb(data, at)
        elif opcode in (0x90, 0xa0, 0xb0, 0xc0):  # the DO_BIND family
            for _ in range({0xa0: 1, 0xc0: 2}.get(opcode, 0)):
                _, at = _uleb(data, at)
            if symbol is None:
                raise DependencyError("Mach-O bind has no symbol")
            if ordinal is not None:
                binds.append((ordinal, symbol, weak_import) if flags else (ordinal, symbol))
        elif opcode == 0xd0 and immediate in (0, 1):  # THREADED: SET_BIND_ORDINAL_TABLE_SIZE_ULEB or APPLY
            if immediate == 0:
                _, at = _uleb(data, at)
        else:
            raise DependencyError("unknown Mach-O bind opcode %#x" % data[at - 1])
    return binds


def _chained_imports(data, weak=False):
    """(library ordinal, symbol) for every LC_DYLD_CHAINED_FIXUPS import; dyld resolves each one at load. weak: and
    whether the import is weak (a missing symbol binds null), as a third item."""
    if len(data) < 28:
        raise DependencyError("truncated Mach-O chained-fixups header")
    version, _, imports, symbols, count, form, names = struct.unpack_from("<7I", data)
    width = {1: 4, 2: 8, 3: 16}.get(form)
    if version != 0 or names != 0 or width is None:
        raise DependencyError("unsupported Mach-O chained-fixups imports (version %d, format %d, symbol format %d)" %
                              (version, form, names))
    if imports > len(data) or count > (len(data) - imports) // width or symbols > len(data):
        raise DependencyError("Mach-O chained-fixups imports extend past their data")
    result = []
    for i in range(count):
        if width == 16:  # DYLD_CHAINED_IMPORT_ADDEND64: 16-bit ordinal, 0xfff1..0xffff are the negative specials
            raw = struct.unpack_from("<Q", data, imports + 16 * i)[0]
            ordinal, offset, is_weak = raw & 0xffff, raw >> 32, bool(raw >> 16 & 1)
            ordinal -= 0x10000 if ordinal > 0xfff0 else 0
        else:  # DYLD_CHAINED_IMPORT[_ADDEND]: 8-bit ordinal, 0xf1..0xff are the negative specials
            raw = struct.unpack_from("<I", data, imports + width * i)[0]
            ordinal, offset, is_weak = raw & 0xff, raw >> 9, bool(raw >> 8 & 1)
            ordinal -= 0x100 if ordinal > 0xf0 else 0
        name_end = data.find(b"\0", symbols + offset)
        if symbols + offset >= len(data) or name_end < 0:
            raise DependencyError("invalid Mach-O chained-fixups import name")
        symbol = data[symbols + offset:name_end].decode("utf-8")
        result.append((ordinal, symbol, is_weak) if weak else (ordinal, symbol))
    return result


def _import(ordinal, dylibs, symbol):
    """Bindings the strict link contract admits: a loaded dylib (1..N), this image (0) or weak-definition lookup (-3).

    -3 is not two-level: dyld resolves it by a process-wide search, in load order, among images with weak
    definitions. It is admitted because ld records it only for a weak definition it resolved while linking. Flat
    lookup (-2) and the main executable (-1) are the unbound dynamic-lookup forms the contract forbids; any other
    ordinal names no image."""
    if ordinal in (-1, -2):
        raise DependencyError("unbound dynamic-lookup/executable import in Mach-O image (%s, %s); use explicit host "
                              "services" % (symbol, "flat lookup" if ordinal == -2 else "main executable"))
    if ordinal < -3 or ordinal > dylibs:
        raise DependencyError("unresolved two-level import %s: library ordinal %d, %d loaded dylibs" % (symbol, ordinal, dylibs))


def _inspect(f, start, length, arch, read_symbols=False, member=False, flat=None):
    end = start + length
    magic = _read(f, start, 8, end)
    fat = {b"\xca\xfe\xba\xbe": (">", False), b"\xbe\xba\xfe\xca": ("<", False),
           b"\xca\xfe\xba\xbf": (">", True), b"\xbf\xba\xfe\xca": ("<", True)}
    if member and (magic == b"!<arch>\n" or magic[:4] in fat):
        raise DependencyError("archive member is not a thin Mach-O object")
    if magic == b"!<arch>\n":
        position, members, strings = start + 8, [], b""
        while position < end:
            header = _read(f, position, 60, end)
            if header[58:] != b"`\n":
                raise DependencyError("invalid archive member header")
            body, size = position + 60, _decimal(header[48:58], "member size")
            if size > end - body:
                raise DependencyError("archive member extends past its archive")
            name, count = header[:16].decode("ascii").strip(), size
            if name.startswith("#1/"):
                n = _decimal(name[3:].encode("ascii"), "member name length")
                if n > count:
                    raise DependencyError("archive member name extends past its member")
                name = _read(f, body, n, body + count).rstrip(b"\0").decode("utf-8")
                body, count = body + n, count - n
            elif name == "//":
                strings = _read(f, body, count, end)
            elif name.startswith("/") and name[1:].isdigit():
                name = strings[int(name[1:]):].split(b"/\n", 1)[0].decode("utf-8")
            if name not in ("/", "//", "/SYM64/") and not name.startswith("__.SYMDEF"):
                item = _inspect(f, body, count, arch, read_symbols=True, member=True)
                if item["kind"] != "object":
                    raise DependencyError("archive member is not a target Mach-O object: " + name)
                # The object is exactly the bytes its own load commands describe. Only Apple ar's newline padding may
                # follow it inside the member; the digest never covers that framing.
                used = item["object_bytes"]
                padding = _read(f, body + used, count - used, body + count)
                if len(padding) >= AR_PADDING or padding != b"\n" * len(padding):
                    raise DependencyError("archive member %s has %d bytes after its Mach-O object that are not Apple ar "
                                          "newline padding" % (name, len(padding)))
                item.update(ordinal=len(members), name=name.removesuffix("/"), sha256=_payload_digest(f, body, used),
                            padding_bytes=len(padding))
                members.append(item)
            position += 60 + size + (size & 1)
        if position != end or not members:
            raise DependencyError("empty or malformed Mach-O archive")
        floors = [m["minimum_os"] for m in members if m["minimum_os"] is not None]
        return {"kind": "archive", "arch": arch, "minimum_os": max(floors, key=version) if floors else None,
                "members": len(members), "archive_members": members, "loads": [], "rpaths": [], "id": ""}
    if magic[:4] in fat:
        endian, wide = fat[magic[:4]]
        n = struct.unpack(endian + "I", magic[4:])[0]
        width = 32 if wide else 20
        if not n or n > (length - 8) // width:
            raise DependencyError("invalid Mach-O slice table")
        for i in range(n):
            data = _read(f, start + 8 + i * width, width, end)
            cpu, subtype = struct.unpack_from(endian + "II", data)
            offset, size = struct.unpack_from(endian + ("QQ" if wide else "II"), data, 8)
            if cpu == CPU[arch] and (subtype & 0xffffff) in ((0, 1) if arch == "arm64" else (3,)):
                if offset < 8 + n * width or offset + size > length:
                    raise DependencyError("Mach-O slice extends past the input or overlaps its header")
                return _inspect(f, start + offset, size, arch, read_symbols, flat=flat)
        raise DependencyError("no baseline %s Mach-O slice" % arch)
    if magic[:4] != b"\xcf\xfa\xed\xfe":
        raise DependencyError("not a 64-bit little-endian Mach-O input for " + arch)
    _, cpu, subtype, filetype, ncmds, sizeofcmds, flags, _ = struct.unpack("<8I", _read(f, start, 32, end))
    if cpu != CPU[arch] or (subtype & 0xffffff) not in ((0, 1) if arch == "arm64" else (3,)):
        raise DependencyError("not a baseline %s Mach-O slice (CPU %#x, subtype %#x)" % (arch, cpu, subtype))
    kinds = {1: "object", 2: "executable", 6: "dylib"}
    if filetype not in kinds:
        raise DependencyError("unsupported Mach-O file type %d" % filetype)
    if filetype != 1 and not flags & 0x80:  # MH_TWOLEVEL
        raise DependencyError("Mach-O image is not two-level namespace")
    commands = _read(f, start + 32, sizeofcmds, end)
    position, floor, loads, rpaths, install_id, symtab = 0, None, [], [], "", None
    code_sections, section_count, instruction_bytes = set(), 0, 0
    binding, chained, ranges = [], [], []
    for _ in range(ncmds):
        if position + 8 > len(commands):
            raise DependencyError("truncated Mach-O load command")
        cmd, size = struct.unpack_from("<II", commands, position)
        if size < 8 or position + size > len(commands):
            raise DependencyError("invalid Mach-O load command size")
        data = commands[position:position + size]
        if cmd == 0x19:  # LC_SEGMENT_64: identify actual externally visible instruction-section entries
            sections = struct.unpack_from("<I", data, 64)[0]
            if 72 + 80 * sections > len(data):
                raise DependencyError("truncated Mach-O section table")
            for i in range(sections):
                at = 72 + i * 80
                section_count += 1
                section_flags = struct.unpack_from("<I", data, at + 64)[0]
                if section_flags & (0x80000000 | 0x400):
                    code_sections.add(section_count)
                    instruction_bytes += struct.unpack_from("<Q", data, at + 40)[0]
        elif cmd == 0x32:  # LC_BUILD_VERSION
            platform, minimum = struct.unpack_from("<II", data, 8)
            if floor is not None:
                raise DependencyError("multiple Mach-O deployment declarations")
            if platform != 1:
                raise DependencyError("Mach-O platform is not macOS (%d)" % platform)
            floor = _packed_version(minimum)
        elif cmd == 0x24:  # LC_VERSION_MIN_MACOSX
            if floor is not None:
                raise DependencyError("multiple Mach-O deployment declarations")
            floor = _packed_version(struct.unpack_from("<I", data, 8)[0])
        elif cmd in (0x25, 0x2f, 0x30):
            raise DependencyError("Mach-O deployment command is not macOS")
        elif cmd in LOAD_DYLIB or cmd == 0xd:
            name = _name(data, struct.unpack_from("<I", data, 8)[0])
            if cmd == 0xd:
                install_id = name
            else:
                loads.append(name)
        elif cmd == 0x8000001c:
            rpaths.append(_name(data, struct.unpack_from("<I", data, 8)[0]))
        elif cmd == 2:  # LC_SYMTAB; undefined dynamic-lookup ordinals evade the strict link contract
            symtab = struct.unpack_from("<4I", data, 8)
        elif cmd in (0x22, 0x80000022):  # LC_DYLD_INFO[_ONLY]: the bind, weak-bind and lazy-bind opcode streams
            binding.append(struct.unpack_from("<6I", data, 16))
        elif cmd == 0x80000034:  # LC_DYLD_CHAINED_FIXUPS: the import table dyld binds
            chained.append(struct.unpack_from("<II", data, 8))
        if member:
            owned = _file_ranges(cmd, data)
            if owned is None:
                raise DependencyError("archive member load command %#x has file data this reader cannot bound" % cmd)
            ranges += owned
        position += size
    if position != len(commands):
        raise DependencyError("inconsistent Mach-O load-command table")
    if floor is None and filetype != 1:
        raise DependencyError("no declared macOS minimum")
    if floor is not None and version(floor) > version(MINIMUM_OS):
        raise DependencyError("requires macOS %s, newer than target %s" % (floor, MINIMUM_OS))
    if filetype == 6 and not install_id:
        raise DependencyError("dylib has no install name")
    object_bytes = max([32 + sizeofcmds] + [offset + size for offset, size in ranges if size])
    if member and object_bytes > length:
        raise DependencyError("Mach-O object data extends past its archive member")
    defined, undefined, entries = set(), set(), set()
    if symtab and (filetype != 1 or read_symbols):
        offset, count, stroff, strsize = symtab
        symbols = _read(f, start + offset, count * 16, end)
        strings = _read(f, start + stroff, strsize, end) if read_symbols or flat else b""
        for i in range(count):
            string_index, kind, section, desc, value = struct.unpack_from("<IBBHQ", symbols, i * 16)
            if kind & 0xe0 or not kind & 1:  # debugging/local symbols are not external bindings
                continue
            is_undefined = kind & 0x0e == 0 and not value
            name = ""
            if read_symbols or flat:
                name_end = strings.find(b"\0", string_index)
                if string_index >= len(strings) or name_end < 0:
                    raise DependencyError("invalid Mach-O symbol string")
                name = strings[string_index:name_end].decode("utf-8")
            if filetype != 1 and is_undefined:
                # 0xfe is a library ordinal only in an image with that many dylibs (mach-o/nlist.h).
                library = desc >> 8
                ordinal = -1 if library == 0xff else -2 if library == 0xfe and len(loads) < 0xfe else library
                # (a flat lookup the input's FLAT_IMPORTS rule names; N_WEAK_REF 0x40 marks a weak reference)
                if not (ordinal == -2 and flat and flat(name, bool(desc & 0x40))):
                    _import(ordinal, len(loads), "symbol table entry %d%s" % (i, " " + name if flat else ""))
            if read_symbols:
                (undefined if is_undefined else defined).add(name)
                if not is_undefined and section in code_sections:
                    entries.add(name)
    # The symbol table describes; dyld binds from LC_DYLD_INFO opcodes or the chained-fixups imports. Check those.
    for bind, bind_size, weak, weak_size, lazy, lazy_size in binding:
        for offset, size, is_lazy, is_weak in ((bind, bind_size, False, False), (weak, weak_size, False, True),
                                               (lazy, lazy_size, True, False)):
            if size:
                for ordinal, symbol, weak_import in _bind_stream(_read(f, start + offset, size, end), is_lazy, is_weak, True):
                    if not (ordinal == -2 and flat and flat(symbol, weak_import)):
                        _import(ordinal, len(loads), symbol)
    for offset, size in chained:
        for ordinal, symbol, weak_import in _chained_imports(_read(f, start + offset, size, end), weak=True):
            if not (ordinal == -2 and flat and flat(symbol, weak_import)):
                _import(ordinal, len(loads), symbol)
    result = {"kind": kinds[filetype], "arch": arch, "minimum_os": floor, "loads": loads,
              "rpaths": rpaths, "id": install_id}
    if member:
        result["object_bytes"] = object_bytes
    if read_symbols:
        result.update(defined_symbols=sorted(defined), undefined_symbols=sorted(undefined), entry_symbols=sorted(entries),
                      instruction_bytes=instruction_bytes)
    return result


def raw_metadata(path, arch, symbols=False, flat=None):
    """Read identity/symbol metadata. An unstamped OBJECT is data here, not an admitted input. flat: a FLAT_IMPORTS rule."""
    if arch not in CPU:
        raise DependencyError("unsupported macOS architecture: " + arch)
    try:
        with open(path, "rb") as f:
            return _inspect(f, 0, os.fstat(f.fileno()).st_size, arch, symbols, flat=flat)
    except (OSError, ValueError, UnicodeError, struct.error) as e:
        raise DependencyError("%s: %s" % (path, e)) from e


def inspect(path, arch, qualifications=None, flat=None):
    """Admit load-command-proven inputs, or precisely receipt-qualified archive members. flat: a FLAT_IMPORTS rule."""
    info = raw_metadata(path, arch, flat=flat)
    if info["kind"] == "archive":
        unstamped = [m for m in info["archive_members"] if m["minimum_os"] is None]
        if unstamped:
            if qualifications is None:
                raise DependencyError("%s: no declared macOS minimum for archive member %d (%s); an exact reviewed "
                                      "source/command/import/ISA receipt is required" %
                                      (path, unstamped[0]["ordinal"], unstamped[0]["name"]))
            qualifications.archive(path, info)
            info["minimum_os"] = MINIMUM_OS
            info["deployment_evidence"] = "load commands plus receipt-qualified unversioned assembly"
        else:
            info["deployment_evidence"] = "load commands"
        info["unversioned_qualified"] = len(unstamped)
    elif info["minimum_os"] is None:
        raise DependencyError("%s: no declared macOS minimum" % path)
    return info


def system_library(path):
    return os.path.normpath(path).startswith(("/usr/lib/", "/System/Library/"))


def _expand(path, loader, executable):
    for prefix, base in (("@loader_path", loader), ("@executable_path", executable)):
        if path == prefix or path.startswith(prefix + "/"):
            return os.path.join(base, path[len(prefix):].lstrip("/")) if base else None
    return path if os.path.isabs(path) else None


class Plan:
    """Exact inputs used by both preflight and production links, not a search-at-copy-time list."""
    def __init__(self, arch, sdk, executable_dir=""):
        self.arch, self.sdk, self.executable_dir = arch, Path(sdk), str(executable_dir)
        self.files: dict[str, dict] = {}
        self.names: dict[str, str] = {}
        self.search: list[str] = []
        self.ffmpeg: tuple[list[str], list[str]] | None = None
        self.sdl: tuple[list[str], list[str]] | None = None
        self.aliases: dict[str, str] = {}
        self.icds: list[str] = []
        self.header_key = b""
        from darwin_archive import from_environment
        self.qualifications = from_environment(arch)

    def alias(self, name, target):
        if name != Path(name).name or name in ("", ".", "..", MANIFEST) or name in self.names:
            raise DependencyError("invalid or colliding runtime alias: " + name)
        if target not in self.names or self.files[self.names[target]]["kind"] != "dylib":
            raise DependencyError("runtime alias must name an admitted dylib: " + target)
        self.aliases[name] = target
        self.names[name] = self.names[target]

    def icd(self, manifest):
        """A loader manifest for an admitted driver dylib, written beside it (ICD_MANIFESTS); only with the loader packaged."""
        if manifest not in ICD_MANIFESTS or manifest in self.names or manifest in self.icds:
            raise DependencyError("unknown or colliding Vulkan driver manifest: " + manifest)
        library = ICD_MANIFESTS[manifest][0]
        for name in ("libvulkan.1.dylib", library):
            if name not in self.names or self.files[self.names[name]]["kind"] != "dylib":
                raise DependencyError("Vulkan driver manifest %s needs an admitted %s" % (manifest, name))
        self.icds.append(manifest)

    def _resolve(self, name, source, rpaths):
        if system_library(name):
            return None
        if name.startswith("@rpath/"):
            suffix = name[len("@rpath/"):]
            candidates = [os.path.join(p, suffix) for p in rpaths + self.search]
        else:
            expanded = _expand(name, str(source.parent), self.executable_dir)
            candidates = [expanded] if expanded else []
        found = list(dict.fromkeys(str(Path(p).resolve()) for p in candidates if p and os.path.isfile(p)))
        if len(found) != 1:
            raise DependencyError("%s: %s dependency %s" % (source, "ambiguous" if found else "unresolved", name))
        return found[0]

    def add(self, path, name=None, inherited=(), flat=None):
        """flat: the FLAT_IMPORTS rule (its name) this one input's flat imports are admitted by; none for its dependencies."""
        source = Path(path).resolve(strict=True)
        key = str(source)
        if key in self.files:
            if name and name != self.files[key]["name"]:
                previous = self.files[key]["name"]
                if name in self.names and self.names[name] != key:
                    raise DependencyError("colliding packaged library name: " + name)
                del self.names[previous]
                self.names[name] = key
                self.files[key]["name"] = name
            return key
        if flat is not None and flat not in FLAT_IMPORTS:
            raise DependencyError("unknown flat-import rule: " + flat)
        info = inspect(source, self.arch, self.qualifications, FLAT_IMPORTS[flat] if flat else None)
        name = name or (Path(info["id"]).name if info["id"] else source.name)
        if name != Path(name).name or name in ("", ".", "..", MANIFEST):
            raise DependencyError("invalid packaged filename: " + name)
        if name in self.names and self.names[name] != key:
            raise DependencyError("colliding packaged library name: " + name)
        self.names[name] = key
        item: dict = dict(info, name=name, sha256=digest(source), dependencies={})
        if flat:
            item["flat_imports"] = flat
        self.files[key] = item
        local = [_expand(p, str(source.parent), self.executable_dir) for p in info["rpaths"]]
        if any(p is None for p in local):
            raise DependencyError("unsupported relative rpath in " + key)
        rpaths = list(dict.fromkeys(local + list(inherited)))
        for dependency in info["loads"]:
            resolved = self._resolve(dependency, source, rpaths)
            if resolved:
                key_of_dependency = self.add(resolved, inherited=rpaths)
                if self.files[key_of_dependency]["kind"] != "dylib":
                    raise DependencyError("runtime load is not a dylib: " + resolved)
                item["dependencies"][dependency] = key_of_dependency
        return key

    def pin_link_flags(self, flags):
        """Resolve every -l against the chosen prefix/SDK and link that exact file."""
        directories, frameworks, rest = [], [], []
        it = iter(flags)
        for flag in it:
            if flag in ("-L", "-F"):
                target = next(it, None)
                if not target:
                    raise DependencyError("missing search path after " + flag)
                (directories if flag == "-L" else frameworks).append(target)
            elif flag.startswith(("-L", "-F")):
                (directories if flag[:2] == "-L" else frameworks).append(flag[2:])
            else:
                rest.append(flag)
        self.search += [str(Path(p).resolve()) for p in directories if str(Path(p).resolve()) not in self.search]
        pinned, inputs = [], []
        it = iter(rest)
        for flag in it:
            if flag == "-framework":
                name = next(it, "")
                if not name or "/" in name:
                    raise DependencyError("invalid -framework name")
                for directory in frameworks:
                    if (Path(directory) / (name + ".framework")).exists():
                        raise DependencyError("non-system framework packaging is not supported: " + name)
                stub = self.sdk / "System/Library/Frameworks" / (name + ".framework") / (name + ".tbd")
                if not stub.is_file():
                    raise DependencyError("missing SDK framework: " + str(stub))
                pinned.append(str(stub))
                continue
            if flag.startswith("-l"):
                name = flag[2:]
                if not name or "/" in name:
                    raise DependencyError("invalid -l library name")
                selected = next((Path(d) / ("lib" + name + suffix) for d in directories for suffix in (".dylib", ".a")
                                 if (Path(d) / ("lib" + name + suffix)).is_file()), None)
                if selected is None:
                    stub = self.sdk / "usr/lib" / ("lib" + name + ".tbd")
                    if not stub.is_file():
                        raise DependencyError("unresolved link library " + flag + " in selected prefix or SDK")
                    pinned.append(str(stub))
                    continue
            elif os.path.isabs(flag) and flag.endswith((".a", ".dylib")):
                selected = Path(flag)
            elif flag == "-pthread":
                pinned.append(flag)
                continue
            else:
                raise DependencyError("unsupported dependency linker argument: " + flag)
            key = self.add(selected)
            if self.files[key]["kind"] not in ("archive", "dylib"):
                raise DependencyError("link input is not an archive or dylib: " + key)
            pinned.append(key)
            inputs.append(key)
        return pinned, inputs

    def unchanged(self):
        if self.qualifications:
            self.qualifications.unchanged()
        for path, item in self.files.items():
            if digest(path) != item["sha256"]:
                raise DependencyError("dependency changed after admission: " + path)


def _run(tool, *args):
    import toolchain  # pyright: ignore[reportMissingImports] -- kit.py supplies the vendored tools path at runtime
    command = [toolchain.need(toolchain.find(tool)), *map(str, args)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise DependencyError("%s failed (%d): %s" % (tool, result.returncode, (result.stdout + result.stderr).strip()))


def icd_manifest(manifest):
    """The Vulkan loader's manifest for a packaged driver: its library_path relative to the manifest's own folder."""
    library, portability = ICD_MANIFESTS[manifest]
    icd: dict[str, str | bool] = {"library_path": "./" + library, "api_version": ICD_API_VERSION}
    if portability:
        icd["is_portability_driver"] = True
    return json.dumps({"file_format_version": "1.0.0", "ICD": icd}, indent=4, sort_keys=True) + "\n"


def package(out, plan, executable="longshot", renderer="longshot_vk.dylib"):
    """Relocate only copied files. A failed admission/rewrite/sign leaves inputs untouched."""
    out = Path(out).resolve()
    plan.unchanged()
    for name, kind in ((executable, "executable"), (renderer, "dylib")):
        key = str((out / name).resolve(strict=True))
        plan.add(key, name)
        if plan.files[key]["kind"] != kind:
            raise DependencyError("wrong product type: " + name)
    with tempfile.TemporaryDirectory(prefix=".macos-package-", dir=out) as temporary:
        staged = Path(temporary)
        products = {p: item for p, item in plan.files.items() if item["kind"] != "archive"}
        for path, item in products.items():
            target = staged / item["name"]
            # A universal input may carry a newer/foreign other slice. Ship only the qualified target slice.
            _run("lipo", path, "-thin", plan.arch, "-output", target) if _is_fat(path) else shutil.copy2(path, target)
            target.chmod(target.stat().st_mode | 0o200)
            changes = []
            if item["kind"] == "dylib":
                changes += ["-id", "@rpath/" + item["name"]]
            for old, dependency in item["dependencies"].items():
                changes += ["-change", old, "@loader_path/" + plan.files[dependency]["name"]]
            for rpath in dict.fromkeys(item["rpaths"]):
                if rpath not in ("@loader_path", "@executable_path"):
                    changes += ["-delete_rpath", rpath]
            if changes:
                _run("install_name_tool", *changes, target)
            _run("codesign", "--force", "--sign", "-", "--timestamp=none", target)
            _run("codesign", "--verify", "--strict", target)
        records = {}
        for path, item in products.items():
            target = staged / item["name"]
            info = inspect(target, plan.arch, flat=FLAT_IMPORTS[item["flat_imports"]] if item.get("flat_imports") else None)
            for name in info["loads"]:
                if not system_library(name) and (not name.startswith("@loader_path/") or
                                                 not (staged / name[len("@loader_path/"):]).is_file()):
                    raise DependencyError("package still depends on an external path: " + name)
            records[item["name"]] = {"sha256": digest(target), "input_sha256": item["sha256"],
                                     "kind": info["kind"], "minimum_os": info["minimum_os"]}
            if item.get("flat_imports"):
                records[item["name"]]["flat_imports"] = item["flat_imports"]
        for alias, target in plan.aliases.items():
            (staged / alias).symlink_to(target)
            records[alias] = dict(records[target], kind="alias", target=target)
        for name in plan.icds:
            (staged / name).write_text(icd_manifest(name), encoding="utf-8")
            records[name] = {"sha256": digest(staged / name), "kind": "icd", "library": ICD_MANIFESTS[name][0]}
        plan.unchanged()
        manifest = {"schema": 1, "arch": plan.arch, "minimum_os": MINIMUM_OS, "files": records}
        (staged / MANIFEST).write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        previous = read_manifest(out, optional=True)
        check_destination(out, manifest, previous)
        for name in sorted(records) + [MANIFEST]:
            os.replace(staged / name, out / name)
        remove_stale(out, previous, manifest)
    return manifest


def _is_fat(path):
    with open(path, "rb") as f:
        return f.read(4) in (b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca", b"\xca\xfe\xba\xbf", b"\xbf\xba\xfe\xca")


def read_manifest(folder, optional=False):
    path = Path(folder) / MANIFEST
    if optional and not path.exists():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        if data["schema"] != 1 or data["arch"] not in CPU or data["minimum_os"] != MINIMUM_OS or not data["files"]:
            raise ValueError("unknown manifest identity")
        for name, item in data["files"].items():
            if name != Path(name).name or name in ("", ".", "..", MANIFEST) or len(item["sha256"]) != 64:
                raise ValueError("invalid packaged file record")
            if item.get("kind") == "alias" and (item.get("target") not in data["files"] or
                                                  data["files"][item["target"]].get("kind") != "dylib"):
                raise ValueError("invalid package alias target")
            if item.get("kind") == "icd" and (name not in ICD_MANIFESTS or item.get("library") != ICD_MANIFESTS[name][0] or
                                              data["files"].get(item["library"], {}).get("kind") != "dylib"):
                raise ValueError("invalid Vulkan driver manifest record")
        return data
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as e:
        raise DependencyError("invalid macOS package manifest %s: %s" % (path, e)) from e


def package_files(folder):
    """Every manifest-owned name, verified. Only alias entries may be symlinks; the maker copies links as links."""
    data = read_manifest(folder)
    for name, item in list(data["files"].items()) + [(MANIFEST, {})]:
        path = Path(folder) / name
        if item.get("kind") == "alias":
            if not path.is_symlink() or os.readlink(path) != item["target"]:
                raise DependencyError("package alias changed before deployment: " + name)
        elif not stat.S_ISREG(os.lstat(path).st_mode):
            raise DependencyError("packaged file is not a regular file: " + name)
        if name != MANIFEST and digest(path) != item["sha256"]:
            raise DependencyError("packaged file changed before deployment: " + name)
    return sorted(data["files"]) + [MANIFEST]


def check_destination(folder, current, previous=None):
    """A leftover SDL3 or loader must not override the newly admitted runtime."""
    for name in RUNTIME_NAMES:
        path = Path(folder) / name
        if name not in current["files"] and os.path.lexists(path):
            old = (previous or {}).get("files", {}).get(name)
            if not old or not path.is_file() or digest(path) != old["sha256"]:
                raise DependencyError("unmanaged or modified runtime would shadow this package: " + str(path))


def remove_stale(folder, previous, current):
    # Remove only unchanged files owned by our previous manifest, never arbitrary user dylibs.
    for name, item in (previous or {}).get("files", {}).items():
        path = Path(folder) / name
        if name not in current["files"] and path.is_file() and digest(path) == item["sha256"]:
            path.unlink()
