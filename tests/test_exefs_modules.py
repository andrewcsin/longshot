"""The mods' code modules built in with the game (nx2/exefs_modules.py), without the game: made-up modules only.

- a mod's module files are exefs/subsdk0..9 (any case); main, sdk and rtld there are a replaced game module, unsupported;
- the system calls a module holds against those host/hos_svc.c answers: one that writes code while the game runs
  (MapProcessMemory and the like) or one the host lacks makes it unsupported, with a note that says which;
- an import no game module defines and host/ does not have makes it unsupported; a weak one or a defined one does not;
  a name with a tab or a line break in it is one line in the note;
- a module the image builder cannot place is unsupported, not a stopped build: a header that asks for gigabytes (not
  even loaded), two headers that disagree about its size, a relocation of a kind the builder does not apply, a
  relocation that points outside the module (into the next mod's), a .text that is not whole words, segments out of
  order or overlapping, a start routine (DT_INIT) outside the module's code;
- the parse is bounded before the loader trusts the module's own sizes (image_refusal, parse): MOD0's .bss end past the
  header's size (the image would grow to 2 GB), a symbol entry size of 1 or more symbols than the bound or past the
  module (millions of entries), a dynamic section without its end, relocation tables past the module or more
  relocations than the bound (DT_RELR's bitmaps unpacked), a start routines' array or an unwind table too long; a
  module file over the bound is not read, and once the modules of one build pass their total the rest are left out;
  a code file over the bound has no hash (never accepted);
- a constant counts as an address only when the code adds it to a register: a number it merely builds does not;
- collect(): host/mods.c's order and switches, a mod that is off, two mods with the same file name both taken, a file
  that is no module, the copies in <work>/exefs_modules and the lines exefs_patches.txt gets; a module of a mod whose
  code the player has not accepted (a new mod, or one whose code changed since) is "unaccepted" with why, on or off,
  and not parsed; the list and the acceptance are exefs_patches.collect's (one helper, make_game.py --mods too);
- load(): the modules by the JSON, each with a name of its own; a copy that is not the listed file stops the lift;
- a real EdenImage over a made-up main and sdk: the modules come after sdk, no address of the game moves, the image
  grows by them, their start routines are entries, and main + a constant a module builds is an entry when it is a code
  address of main that was none (in the middle of a function); a real a64_lift.Lifter then has a function at each;
- the regions the host answers svcQueryMemory from (nx2/standalone.py): a module's .text, .rodata and .data with .bss,
  back to back; and a chunk boundary at each mod module's start when boundaries are kept (nx2/chunks.py).

python -I -B tests/test_exefs_modules.py
"""
import json
import os
import struct
import sys
import tempfile

RUN_ALL_MODULES = ["lz4"]

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import mods_build  # noqa: E402  (write_lists: mods.json and its trust file, where acceptance is read)
import kit  # noqa: E402,F401  (a64-kit on the path)
import exefs_modules as em  # noqa: E402
import exefs_patches as ep  # noqa: E402

RET, NOP = 0xD65F03C0, 0xD503201F


def need(ok, what):
    if not ok:
        raise SystemExit("test_exefs_modules: " + what)


def svc(n):
    return 0xD4000001 | (n << 5)


def bl(pc, target):
    return 0x94000000 | (((target - pc) >> 2) & 0x3FFFFFF)


def const(reg, value):
    """movz w<reg>, #lo ; movk w<reg>, #hi, lsl 16"""
    return [0x52800000 | ((value & 0xFFFF) << 5) | reg, 0x72A00000 | ((value >> 16) << 5) | reg]


def added(reg, value):
    """the constant, then add x16, x16, x<reg>: an offset from an address"""
    return const(reg, value) + [0x8B000000 | (reg << 16) | (16 << 5) | 16]


def nso(code, symbols=(), init=0x20, relocs=(), bss_end=None, rodata=0x1000, data_at=0x2000, text_size=0x1000, dyn=()):
    """A made-up NSO file, nothing compressed: .text at 0 (a ret, MOD0's offset, then `code` from +0x20), .rodata at
    0x1000 (MOD0, the symbol table and its strings, the relocations at +0x800), .data at 0x2000 (the dynamic section),
    0x100 bytes of .bss. symbols: (name, defined, weak); relocs: (offset, type number, addend); bss_end: MOD0's (from
    MOD0; by default the .data's end); rodata, data_at: where those two are in memory; text_size: .text's size;
    dyn: (tag, value) of the dynamic section, in place of its own of that tag, or added"""
    text = bytearray(text_size)
    struct.pack_into("<II", text, 0, RET, rodata)
    struct.pack_into("<%dI" % len(code), text, 0x20, *code)
    ro = bytearray(0x1000)
    ro[0:4] = b"MOD0"
    bss_end = data_at + 0x200 - rodata if bss_end is None else bss_end
    struct.pack_into("<6i", ro, 4, data_at - rodata, data_at + 0x100 - rodata, bss_end, 0, 0, data_at + 0x100 - rodata)
    # (.dynamic, .bss, no unwind table, module object)
    symtab, strs = 0x40, b"\0"
    table = bytearray(24)   # (the null symbol)
    for name, defined, weak in symbols:
        table += struct.pack("<IBBHQQ", len(strs), (2 if weak else 1) << 4 | 2, 0, 1 if defined else 0, 0x40 if defined else 0, 0)
        strs += name.encode() + b"\0"
    strtab = symtab + len(table)
    ro[symtab:strtab] = table
    ro[strtab:strtab + len(strs)] = strs
    data = bytearray(0x200)
    for i, (offset, kind, addend) in enumerate(relocs):
        struct.pack_into("<QQq", ro, 0x800 + 24 * i, offset, kind, addend)
    own = [(12, init), (6, rodata + symtab), (5, rodata + strtab), (10, len(strs)), (11, 24)]
    own += [(7, rodata + 0x800), (8, 24 * len(relocs)), (9, 24)] if relocs else []
    given = dict(dyn)
    own = [(t, given.pop(t, v)) for t, v in own] + list(given.items()) + [(0, 0)]
    struct.pack_into("<%dQ" % (2 * len(own)), data, 0, *[v & (2 ** 64 - 1) for pair in own for v in pair])
    head = bytearray(0x100)
    head[0:4] = b"NSO0"
    off = 0x100
    for i, (mem, blob) in enumerate(((0, text), (rodata, ro), (data_at, data))):
        struct.pack_into("<III", head, 0x10 + 0x10 * i, off, mem, len(blob))
        struct.pack_into("<I", head, 0x60 + 4 * i, len(blob))
        off += len(blob)
    struct.pack_into("<I", head, 0x3C, 0x100)
    return bytes(head + text + ro + data)


# the made-up game: main's start routine calls its function at +0x100 (four instructions: +0x108 is in its middle)
MAIN = nso([bl(0x20, 0x100), RET] + [NOP] * 54 + [NOP, NOP, NOP, RET], symbols=[("game_export", True, False)])
SDK = nso([RET], symbols=[("sdk_export", True, False)])
# a mod's module: finds main as the kernel reports it, logs, and builds four constants: main's function (an entry already),
# the middle of it (a new entry), an address that is no instruction's and one outside main's code
# (and a fifth it only builds: main+0x104 is an instruction of main, and no entry for that)
BRIDGE = nso(added(10, 0x100) + added(11, 0x108) + added(12, 0x10A) + added(13, 0x5000) + const(14, 0x104) + [svc(6), svc(0x27), RET])
HOOKER = nso([svc(6), svc(0x74), RET])            # (maps the game's code a second time: installs hooks at run time)
ODD_CALL = nso([svc(0x7F), RET])                  # (a system call the host does not have)
IMPORTER = nso([RET], symbols=[("game_export", False, False), ("sdk_export", False, False), ("imp_only", False, False),
                               ("weak_missing", False, True), ("own", True, False)])
LOST = nso([RET], symbols=[("nowhere_to_be_found", False, False)])
LOST_ODD = nso([RET], symbols=[("a name\twith a tab\nand a second line\tmodule\t", False, False)])
RELATIVE, TLSDESC = 1027, 1030   # (the loader's names: third_party/a64-kit/tools/nso.py)
RELOCATED = nso([RET], relocs=[(0x2100, RELATIVE, 0x20)])                 # (a relocation as every module has them)
ODD_RELOC = nso([RET], relocs=[(0x2100, TLSDESC, 0)])                     # (one hos/nx_image.py stops the lift at)
UNKNOWN_RELOC = nso([RET], relocs=[(0x2100, 999, 0)])
FAR_RELOC = nso([RET], relocs=[(0x7000000, RELATIVE, 0)])                 # (outside the module, outside the image)
NEXT_RELOC = nso([RET], relocs=[(0x3020, RELATIVE, 0)])                   # (in the module after it)
LONG_BSS = nso([RET], bss_end=0x5000)                                     # (MOD0 says more .bss than the file's header)
ODD_TEXT = nso([RET], text_size=0xFFE)                                    # (nx_image._entries unpacks .text as whole words)
DATA_FIRST = nso([RET], rodata=0x2000, data_at=0x1000)                    # (standalone.regions wants .text, .rodata, .data)
OVERLAP = nso([RET], data_at=0x1800)                                      # (.data over the end of .rodata)
INIT_OUT = nso([RET], init=0x1800)                                        # (its start routine in its .rodata)
INIT_ODD = nso([RET], init=0x22)                                          # (its start routine not at an instruction)


def patched(data, at, blob):
    """the file with blob at its byte offset at (.text is at 0x100 in the file, .rodata at 0x1100: MOD0 there)"""
    return data[:at] + blob + data[at + len(blob):]


ROFILE = 0x1100   # (where nso()'s .rodata is in its file, with a .text of 0x1000)
BIG_BSS_END = nso([RET], bss_end=0x7FFF0000)                              # (MOD0: grow the image to 2 GB)
SYMENT_1 = nso([RET], dyn=[(11, 1)])                                      # (each byte a symbol: millions of entries)
MANY_SYMBOLS = nso([RET], dyn=[(5, 0x1040 + 24 * 70000)])                 # (DT_STRTAB far after DT_SYMTAB)
SYMBOLS_PAST = nso([RET], dyn=[(5, 0x1040 + 24 * 1000)])
RELA_PAST = nso([RET], dyn=[(7, 0x1800), (8, 0x100000)])
RELR_PAST = nso([RET], dyn=[(36, 0x1800), (35, 0x100000)])
RELR_MANY = patched(nso([RET], dyn=[(36, 0x1800), (35, 64 * 8)]), ROFILE + 0x800, b"\xff" * (64 * 8))   # (64 bitmaps: 4032)
INITS_LONG = nso([RET], dyn=[(25, 0x1800), (27, 8 * 5000)])
UNWIND_LONG = patched(patched(nso([RET]), ROFILE + 0x10, struct.pack("<ii", 0x900, 0x910)), ROFILE + 0x900,
                      bytes([1, 0x1B, 0x03, 0x3B]) + struct.pack("<iI", 0, 0x100000))   # (.eh_frame_hdr: a million entries)


def huge(data):
    """the file with a .bss of 4 GB in its header"""
    head = bytearray(data[:0x100])
    struct.pack_into("<I", head, 0x3C, 0xFFFFF000)
    return bytes(head) + data[0x100:]


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def main():
    import nso as kit_nso
    import nso2  # noqa: F401

    have = em.host_svcs()
    need({6, 0x27, 0x29} <= have and not have & set(em.CODE_WRITERS) and 0x7F not in have,
         "host/hos_svc.c's system calls are not read from its case labels: %s" % sorted(have))

    with tempfile.TemporaryDirectory(prefix="exefs-modules-") as tmp:
        def loaded(data, name="subsdk7"):
            path = os.path.join(tmp, "one", name)
            write(path, data)
            return kit_nso.Nso(path)

        b = loaded(BRIDGE)
        need(em.svcs_of(b) == {6, 0x27}, "a module's system calls: %s" % sorted(em.svcs_of(b)))
        need(em.code_constants(b) == {0x100, 0x108, 0x10A, 0x5000},
             "a module's constants (those it adds to a register, not the one it only builds): %s" % sorted(hex(v) for v in em.code_constants(b)))
        known = {"game_export", "sdk_export", "imp_only"}.__contains__
        need(em.classify(b, have, known) == ("module", ""), "a module of code and known system calls is not taken")
        kind, note = em.classify(loaded(HOOKER), have, known)
        need(kind == "unsupported" and "MapProcessMemory" in note and "while the game runs" in note,
             "a module that writes code at run time is taken, or its note does not say why: %s %s" % (kind, note))
        kind, note = em.classify(loaded(ODD_CALL), have, known)
        need(kind == "unsupported" and "0x7f" in note, "a system call the host lacks is not named: %s %s" % (kind, note))
        need(em.classify(loaded(IMPORTER), have, known) == ("module", ""),
             "imports the game or host/ has, a weak one and the module's own symbol make a module unsupported")
        kind, note = em.classify(loaded(LOST), have, known)
        need(kind == "unsupported" and "nowhere_to_be_found" in note, "a missing import is not named: %s %s" % (kind, note))
        kind, note = em.classify(loaded(LOST_ODD), have, known)
        need(kind == "unsupported" and "\t" not in note and "\n" not in note and "a name with a tab and a second line module" in note,
             "a symbol's name puts a tab or a line break into the note: %r" % note)

        # ---- what the image builder cannot place
        need(em.classify(loaded(RELOCATED), have, known) == ("module", ""), "a module with an ordinary relocation is not taken")
        for data, why in ((ODD_RELOC, "it has a relocation of a kind the build does not apply (TLSDESC)"),
                          (UNKNOWN_RELOC, "it has a relocation of a kind the build does not apply (999)"),
                          (FAR_RELOC, "a relocation of it points outside the module (at +0x7000000 of 0x3000 bytes)"),
                          (NEXT_RELOC, "a relocation of it points outside the module (at +0x3020 of 0x3000 bytes)"),
                          (LONG_BSS, "its two headers disagree about its size (0x6000 bytes loaded, 0x3000 in the file's header)"),
                          (ODD_TEXT, "its code is not whole instructions (.text at +0x0, 0xffe bytes)"),
                          (DATA_FIRST, "its segments are out of order or overlap (.text +0x0, .rodata +0x2000, .data +0x1000)"),
                          (OVERLAP, "its segments are out of order or overlap (.text +0x0, .rodata +0x1000, .data +0x1800)"),
                          (INIT_OUT, "its start routine (DT_INIT, +0x1800) is not in its code"),
                          (INIT_ODD, "its start routine (DT_INIT, +0x22) is not in its code")):
            got = em.classify(loaded(data), have, known)
            need(got == ("unsupported", why), "a module the image builder cannot place: %r, expected %r" % (got, why))
        # ---- the parse, bounded before the loader trusts the module's own sizes
        def refused(data):
            path = os.path.join(tmp, "one", "subsdk7")
            write(path, data)
            try:
                return "parsed: %s" % (em.classify(em.parse(path), have, known),)
            except em.Refused as e:
                return str(e)
        need(refused(BRIDGE) == "parsed: ('module', '')" and refused(RELOCATED) == "parsed: ('module', '')",
             "parse refuses a module the loader reads: %r" % refused(BRIDGE))
        kept = em.MAX_DYNAMIC, em.MAX_RELOCS
        try:
            em.MAX_RELOCS = 1000
            for data, why in ((BIG_BSS_END, "its two headers disagree about its size (0x7fff1000 bytes loaded, 0x3000 in the file's header)"),
                              (SYMENT_1, "its symbol table's entries are 1 bytes, not 24"),
                              (MANY_SYMBOLS, "its symbol table has 70000 entries, more than 65536"),
                              (SYMBOLS_PAST, "its symbol table runs past its end"),
                              (RELA_PAST, "its relocation table runs past its end"),
                              (RELR_PAST, "its packed relocations run past its end, or are more than 1000 words"),
                              (RELR_MANY, "it has 4032 relocations, more than 1000"),
                              (INITS_LONG, "its array of start routines runs past its end, or has more than 4096 entries"),
                              (UNWIND_LONG, "its unwind table has 1048576 entries: more than 262144, or past its end"),
                              (LONG_BSS, "its two headers disagree about its size (0x6000 bytes loaded, 0x3000 in the file's header)")):
                got = refused(data)
                need(got == why, "a module whose own sizes are not bounded: %r, expected %r" % (got, why))
            em.MAX_DYNAMIC = 4
            need(refused(BRIDGE) == "its dynamic section has more than 4 entries", "a dynamic section without its end in the bound")
        finally:
            em.MAX_DYNAMIC, em.MAX_RELOCS = kept
        need(em.header_refusal(huge(BRIDGE)) == "its header asks for 4096 MB of memory: no code module is that large" and
             em.header_refusal(BRIDGE) == "" and em.header_refusal(b"not a module at all") == "", "a header that asks for gigabytes")

        # ---- the mods, as host/mods.c orders and switches them
        game, exefs, work = os.path.join(tmp, "game"), os.path.join(tmp, "exefs"), os.path.join(tmp, "work")
        mods = os.path.join(game, "mods")
        write(os.path.join(exefs, "main"), MAIN)
        write(os.path.join(exefs, "sdk"), SDK)
        write(os.path.join(mods, "a-bridge/exefs/SubSdk7"), BRIDGE)
        write(os.path.join(mods, "a-bridge/exefs/notes.ips"), b"x")
        write(os.path.join(mods, "b-bridge/exefs/subsdk7"), BRIDGE + b"\0")   # (the same file name, another mod)
        write(os.path.join(mods, "c-hooker/exefs/subsdk9"), HOOKER)
        write(os.path.join(mods, "d-off/exefs/subsdk1"), BRIDGE)
        write(os.path.join(mods, "e-main/exefs/main"), MAIN)
        write(os.path.join(mods, "f-junk/exefs/subsdk2"), b"not a module at all")
        write(os.path.join(mods, "g-lost/exefs/subsdk3"), LOST)
        write(os.path.join(mods, "h-huge/exefs/subsdk5"), huge(BRIDGE))
        write(os.path.join(mods, "i-reloc/exefs/subsdk6"), ODD_RELOC)
        write(os.path.join(mods, "_skipped/exefs/subsdk4"), BRIDGE)
        write(os.path.join(mods, "j-new/exefs/subsdk8"), BRIDGE)          # (not in the list: not accepted yet)
        write(os.path.join(mods, "k-changed/exefs/subsdk8"), BRIDGE)      # (accepted, then its code changed)
        need(em.module_files(os.path.join(mods, "a-bridge")) == (["SubSdk7"], []) and
             em.module_files(os.path.join(mods, "e-main")) == ([], ["main"]) and em.module_files(os.path.join(mods, "nope")) == ([], []),
             "a mod's module files are not subsdk0..9, with the replaced game modules apart")
        def accepted(name, on=True):
            """the mod's entry with its code accepted as it is (a mod without code: none to accept)"""
            h = ep.code_hash(os.path.join(mods, name))
            return dict({"id": "local/" + name, "enabled": on}, **({"accepted": h} if h else {}))
        listed = [accepted("b-bridge"), accepted("d-off", False)] + [accepted(n) for n in (
            "a-bridge", "c-hooker", "e-main", "f-junk", "g-lost", "h-huge", "i-reloc")]
        listed.append({"id": "local/k-changed", "enabled": True, "accepted": "fnv1a64:0123456789abcdef"})

        def put_list():
            mods_build.write_lists(os.path.join(game, "mods.json"), listed)
        put_list()
        logged = []
        files = em.collect(exefs, game, work, log=logged.append)
        got = [(f["mod"], f["file"], f["kind"], f["copy"]) for f in files]
        need(got == [("b-bridge", "subsdk7", "module", "1.subsdk7"), ("d-off", "subsdk1", "off", ""),
                     ("a-bridge", "SubSdk7", "module", "2.subsdk7"), ("c-hooker", "subsdk9", "unsupported", ""),
                     ("e-main", "main", "unsupported", ""), ("f-junk", "subsdk2", "unsupported", ""),
                     ("g-lost", "subsdk3", "unsupported", ""), ("h-huge", "subsdk5", "unsupported", ""),
                     ("i-reloc", "subsdk6", "unsupported", ""), ("k-changed", "subsdk8", "unaccepted", ""),
                     ("j-new", "subsdk8", "unaccepted", "")], "collect: %r" % got)
        need(files[9]["note"] == "not accepted yet: its code changed since it was accepted, and the Mods tab asks again" and
             files[10]["note"] == "not accepted yet: the Mods tab asks first", "the unaccepted modules' notes: %r" % [f["note"] for f in files[9:]])
        need("4096 MB" in files[7]["note"] and "TLSDESC" in files[8]["note"], "the notes of the two the image builder cannot place: %r"
             % [f["note"] for f in files[7:]])
        need("replaces the game's main" in files[4]["note"] and "not a code module" in files[5]["note"] and
             "\t" not in files[5]["note"] and "nowhere_to_be_found" in files[6]["note"], "the notes: %r" % [f["note"] for f in files])
        need(sorted(os.listdir(os.path.join(work, "exefs_modules"))) == ["1.subsdk7", "2.subsdk7"] and
             open(os.path.join(work, "exefs_modules", "2.subsdk7"), "rb").read() == BRIDGE, "the copies the lift reads")
        need(files[0]["hash"] == "%08x" % ep.fnv32(BRIDGE + b"\0") and len(logged) == 12, "the hash is not host/mods.c's FNV-1a")
        need(logged[0].startswith("exefs: the mods' order and switches: ") and "mods.json" in logged[0],
             "which list the modules were read by is not said: %r" % logged[:1])
        # (modules and patch files follow ONE list: the same arguments to exefs_patches.ordered, whatever the folders hold)
        real, calls = ep.ordered, []

        def spy(*args, **kw):
            calls.append((args[1:3] + args[4:], kw))   # (the list, the old file, the game folder's beside it; not the log)
            return real(*args, **kw)
        user_dir = os.path.join(tmp, "user")
        os.makedirs(user_dir)
        mods_build.write_lists(os.path.join(user_dir, "mods.json"), [accepted("c-hooker", False), accepted("a-bridge")])
        given = os.path.join(tmp, "given.json")   # (make_game.py --mods)
        mods_build.write_lists(given, [{"id": "local/a-bridge", "enabled": True}, accepted("b-bridge")])
        ep.ordered = spy
        try:
            for user, given_list in ((None, None), (user_dir, None), (user_dir, given)):
                calls.clear()
                ep.collect(exefs, game, log=lambda *_: None, user=user, mods=given_list)
                em.collect(exefs, game, None, log=lambda *_: None, user=user, mods=given_list)
                need(len(calls) == 2 and calls[0] == calls[1], "modules and patch files read different lists (user %r, --mods %r): %r"
                     % (user, given_list, calls))
        finally:
            ep.ordered = real
        got = [(f["mod"], f["kind"]) for f in em.collect(exefs, game, None, log=lambda *_: None, user=user_dir)][:2]
        need(got == [("c-hooker", "off"), ("a-bridge", "module")], "the user folder's mods.json is not the modules' list: %r" % got)
        got = [(f["mod"], f["kind"]) for f in em.collect(exefs, game, None, log=lambda *_: None, user=user_dir, mods=given)][:2]
        need(got == [("a-bridge", "unaccepted"), ("b-bridge", "module")], "make_game.py --mods is not the modules' list: %r" % got)
        os.remove(os.path.join(user_dir, "mods.json"))
        put_list()
        listing = os.path.join(tmp, "exefs_patches.txt")
        ep.write_list(files, listing)
        text = open(listing, encoding="utf-8").read()
        need(("a-bridge\tSubSdk7\t%08x\tmodule\t\n" % ep.fnv32(BRIDGE)) in text and "d-off" not in text and
             "j-new\tsubsdk8\t\tunaccepted\tnot accepted yet: the Mods tab asks first\n" in text and   # (not read: no FNV-1a)
             "c-hooker\tsubsdk9\t%08x\tunsupported\tit changes the game's code" % ep.fnv32(HOOKER) in text,
             "the modules' lines in exefs_patches.txt:\n" + text)
        # (the bounds of one build: a file over its size is not read, and the modules together; a code file over its size
        # has no hash, so its mod is never accepted)
        kept = em.MAX_FILE, em.MAX_TOTAL, ep.CODE_FILE_MAX
        try:
            em.MAX_TOTAL = 0x3000   # (one made-up module's header size)
            got = [(f["mod"], f["kind"], f["note"]) for f in em.collect(exefs, game, None, log=lambda *_: None)][:3]
            need(got[0][:2] == ("b-bridge", "module") and got[2][:2] == ("a-bridge", "unsupported") and
                 "together: it is left out" in got[2][2], "the modules of one build are not bounded together: %r" % got)
            em.MAX_TOTAL, em.MAX_FILE = kept[1], 0x1000
            got = em.collect(exefs, game, None, log=lambda *_: None)[0]
            need(got["kind"] == "unsupported" and got["note"].startswith("the file is over") and got["hash"] == got["sha1"] == "",
                 "a module file over the bound is read: %r" % got)
            ep.CODE_FILE_MAX = 0x1000
            need(ep.code_hash(os.path.join(mods, "a-bridge")) == "unreadable", "a code file over the bound is hashed")
            need(em.collect(exefs, game, None, log=lambda *_: None)[0]["note"] == "a code file cannot be read, or is over 0 MB",
                 "a mod with a code file over the bound is not left out as never accepted")
        finally:
            em.MAX_FILE, em.MAX_TOTAL, ep.CODE_FILE_MAX = kept

        # (no supported module left: the folder of copies goes)
        os.remove(os.path.join(mods, "a-bridge/exefs/SubSdk7"))
        os.remove(os.path.join(mods, "b-bridge/exefs/subsdk7"))
        need(not any(f["copy"] for f in em.collect(exefs, game, work, log=lambda *_: None)) and
             not os.path.exists(os.path.join(work, "exefs_modules")), "copies of modules no longer there are kept")
        write(os.path.join(mods, "a-bridge/exefs/SubSdk7"), BRIDGE)
        write(os.path.join(mods, "b-bridge/exefs/subsdk7"), BRIDGE + b"\0")
        files = em.collect(exefs, game, work, log=lambda *_: None)

        # ---- the lift's side
        path = os.path.join(work, "exefs_modules.json")
        with open(path, "w", encoding="utf-8") as f:
            json.dump([m for m in files if m["kind"] == "module"], f)
        need(em.load(None) == [] or os.environ.get(em.ENV), "modules are loaded without the lift being told of any")
        ms = em.load(path, log=lambda *_: None)
        need([(m.name, m.mod) for m in ms] == [("mod1.subsdk7", "b-bridge"), ("mod2.subsdk7", "a-bridge")], "load: %r" % [(m.name, m.mod) for m in ms])
        with open(os.path.join(work, "exefs_modules", "1.subsdk7"), "ab") as f:
            f.write(b"!")
        try:
            em.load(path, log=lambda *_: None)
            need(False, "a copy that is not the listed file is loaded")
        except SystemExit:
            pass
        em.collect(exefs, game, work, log=lambda *_: None)

        import image
        import a64_lift
        import standalone
        import chunks
        old = os.environ.pop(em.ENV, None)
        try:
            plain = image.EdenImage(exefs)
            os.environ[em.ENV] = path
            img = image.EdenImage(exefs)
        finally:
            os.environ.pop(em.ENV, None)
            if old is not None:
                os.environ[em.ENV] = old
        names = [m.name for m in img.modules]
        need(names == ["main", "sdk", "mod1.subsdk7", "mod2.subsdk7"], "the modules' order: %r" % names)
        need([m.base for m in img.modules[:2]] == [m.base for m in plain.modules] and img.modules[2].base == plain.end and
             img.modules[3].base == plain.end + 0x3000 and img.end == plain.end + 0x6000,
             "a module moves the game's addresses, or is not laid out after its last module")
        main_base, m1, m2 = img.modules[0].base, img.modules[2].base, img.modules[3].base
        need(img.entries - plain.entries == {m1, m1 + 0x20, m2, m2 + 0x20, main_base + 0x108},
             "the new entries are not the modules' starts, their start routines and main's address in the middle of a function: %r"
             % sorted(hex(e) for e in img.entries - plain.entries))
        need(main_base + 0x100 in plain.entries and plain.entries <= img.entries, "the game's own entries changed")
        need(img.read(m1 + 0x20, 4) == struct.pack("<I", const(10, 0x100)[0]), "the module's bytes are not in the image")
        lifter = a64_lift.Lifter(img)
        lifter.discover()
        need({m1 + 0x20, m2 + 0x20, main_base + 0x108} <= set(lifter.funcs), "the lifter has no function at a module's start routine or at main's new entry")
        need(sorted(lifter.funcs[main_base + 0x108][0]) == [main_base + 0x108, main_base + 0x10C], "main's new entry is not the rest of its function")

        meta = img.write(os.path.join(tmp, "image"))
        regions = standalone.regions(meta)
        need(len(regions) == 12 and regions[0] == (main_base, 0x1000, 5) and regions[1] == (main_base + 0x1000, 0x1000, 1) and
             regions[2] == (main_base + 0x2000, 0x1000, 3) and regions[6] == (m1, 0x1000, 5) and regions[-1] == (m2 + 0x2000, 0x1000, 3),
             "the regions: %r" % [(hex(a), hex(s), p) for a, s, p in regions])
        need(all(a + s == b for (a, s, _), (b, _, _) in zip(regions, regions[1:])) and regions[-1][0] + regions[-1][1] == img.end,
             "the regions are not back to back over the whole image")
        lines = "\n".join(standalone.region_lines(meta))
        need("const int hos_region_count = 12;" in lines and "const unsigned char hos_region_perm[] = {5, 1, 3, 5, 1, 3, 5, 1, 3, 5, 1, 3};" in lines
             and ("%#xULL" % m2) in lines, "hos_image.c's region table:\n" + lines)

        need(chunks.with_mod_modules([], img) == [] and chunks.with_mod_modules([main_base + 0x100], plain) == [main_base + 0x100] and
             chunks.with_mod_modules([main_base + 0x100], img) == [main_base + 0x100, m1, m2],
             "kept chunk boundaries do not get one at each mod module's start (and only kept ones do)")
    print("PASS: mods' code modules: which are taken and why not, the mods' order, after the game's modules, entries, regions, chunks")


if __name__ == "__main__":
    main()
