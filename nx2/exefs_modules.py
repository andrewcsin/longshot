"""(longshot) The mods' code modules, built into the game: exefs/subsdk0 .. subsdk9 of the mods that are on.

A console or an emulator lays a mod's exefs folder over the game's, so a subsdk file in it is one more module: the loader
maps it with the game's, the game's dynamic linker relocates it, binds its imports and calls its start routine (DT_INIT)
before the game's own. Longshot translates code ahead of time, so the module is taken when the game is built: the lift
(nx2/image.py) loads it with the game's modules, relocates and binds it as it does theirs, and translates it; the game
calls its start routine after the game's modules' (host/hos_main.c, from gen/hos_image.c). A new module, a changed one or
a mod switched on or off applies at the next build, as an ExeFS patch does. As for the patch files, a module goes in only
when its mod's code is the one the player accepted on the Mods tab (mods.json's "accepted": exefs_patches.mods_in_order);
otherwise it is "unaccepted" in exefs_patches.txt, with why, and its file is not parsed at all.

What this takes is the module that only adds code and reaches the game through what the build already has: a pointer the
mod's patch file reads (nx2/exefs_patches.py), the game's functions called by address, the system calls the host has. It
is laid out AFTER the game's last module (sdk), not between subsdk* and sdk where the console puts it: no address of the
game moves then, and only the module's own code is new to compile. A module finds the game's main by asking the kernel
for the regions below its own (host/hos_svc.c answers svcQueryMemory module by module), which works from there. Two mods
may ship the same file name: the names only say that the file is a module.

A module is unsupported, and left out with a note, when
- it is not an NSO this loader reads, or one the image builder cannot place: a size in its header no code module has, its
  two headers disagreeing about its size, code that is not whole instructions, segments out of order or overlapping, a
  start routine (DT_INIT) outside its code, a relocation of a kind hos/nx_image.py does not apply or one that points
  outside the module (a mod's file is from anywhere: what would stop the lift or the game at every start is found here,
  and the mod left out);
- it holds a system call that maps the game's code a second time or makes code memory (MapProcessMemory, MapProcessCodeMemory,
  SetProcessMemoryPermission, CreateCodeMemory, ControlCodeMemory): such a module installs its hooks by writing instructions
  into the game while it runs (exlaunch and the like), and translated code has no instructions to write into;
- it holds another system call host/hos_svc.c does not have (the game would stop at it);
- it imports a function no module of the game defines and host/ does not have.
exefs/main, exefs/sdk and exefs/rtld in a mod (a replaced module of the game) are not taken: unsupported.

The game's addresses a module reaches: a function it calls by address is found by the lift already when it is a function
of the game (nearly always). An address in the MIDDLE of a function, which a module jumps back to after its patch's stub,
is not: the lift is told every constant the module's code builds (MOVZ + MOVK on one register) and then adds to another
register (the game's start: `add x16, x16, x17`), when it is a code address of main, as an extra entry
(EdenImage.entries). An entry in the middle of a game function cuts that function in two there, the first part going on
into the second by a tail call: correct, and a call slower at that place. So only constants that are added to something
count; a number the module merely uses (a size, a speed) is no address.

  python -I nx2/exefs_modules.py --exefs <dir> --game <game folder> [--work <dir>]
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import exefs_patches  # noqa: E402  (the mods, their order and switches: one rule for patches and modules)

ENV = "OOT_EXEFS_MODULES"   # (the lift's: the JSON collect() writes, nx2/image.py loads the modules it names)
NAMES = tuple("subsdk%d" % i for i in range(10))
REPLACED = ("main", "sdk", "rtld")
HOST_SVC = os.path.join(HERE, "..", "host", "hos_svc.c")
# (system calls a module uses to write instructions while the game runs)
CODE_WRITERS = {0x4B: "CreateCodeMemory", 0x4C: "ControlCodeMemory", 0x73: "SetProcessMemoryPermission",
                0x74: "MapProcessMemory", 0x77: "MapProcessCodeMemory"}
RELOCATIONS = ("RELATIVE", "ABS64", "GLOB_DAT", "JUMP_SLOT")   # (the kinds hos/nx_image.py _relocate applies)
MAX_IMAGE = 64 << 20   # (a module's size in memory; the game's own largest but main is 17 MB, a mod's module a few hundred KB)


def _line(text):
    """A text for one line of a list or a log: no tab, no line break"""
    return " ".join(str(text).replace("\t", " ").split())


def header_refusal(raw):
    """Why a file with these bytes is not read at all, or "": an NSO header that asks for more memory than a code module
    has (the loader would allocate what the header says, before anything else is looked at)"""
    if raw[:4] != b"NSO0" or len(raw) < 0x40:
        return ""   # (the loader says what it is not)
    end = 0
    for i in range(3):
        _, mem, size = struct.unpack_from("<III", raw, 0x10 + 0x10 * i)
        end = max(end, mem + size)
    end += struct.unpack_from("<I", raw, 0x3C)[0]
    return "its header asks for %d MB of memory: no code module is that large" % (end >> 20) if end > MAX_IMAGE else ""


def slot_size(module):
    """A module's size in the image (nx2/image.py eden_size): its .data segment's end and the header's .bss size, in pages"""
    off, size, _ = module.segments[2]
    return (off + size + module.bss_size + 0xFFF) & ~0xFFF


def malformed(module):
    """Why the image builder cannot place a loaded module, or "": what would stop the lift (hos/nx_image.py raises on an
    unknown relocation, and its _entries reads .text as whole words), stop the build's region table (nx2/standalone.py
    regions wants .text, .rodata, .data in that order), write into another module, make the image longer than its slot,
    or have the game call a start routine that is not in the module's code"""
    size = slot_size(module)
    if size > MAX_IMAGE:
        return "its header asks for %d MB of memory: no code module is that large" % (size >> 20)
    (text, text_size, _), (ro, ro_size, _), (data, _, _) = module.segments
    if text % 4 or text_size % 4:
        return "its code is not whole instructions (.text at +%#x, %#x bytes)" % (text, text_size)
    if not (text + text_size <= ro and ro + ro_size <= data):   # (before the size: slot_size takes .data as the last)
        return "its segments are out of order or overlap (.text +%#x, .rodata +%#x, .data +%#x)" % (text, ro, data)
    if len(module.image) > size:
        return "its two headers disagree about its size (%#x bytes loaded, %#x in the file's header)" % (len(module.image), size)
    init = module.dynamic.get("INIT", [None])[0]
    if init is not None and not (text <= init < text + text_size and not init % 4):
        return "its start routine (DT_INIT, +%#x) is not in its code" % init
    odd = sorted({str(r["type"]) for r in module.relocs if r["type"] not in RELOCATIONS})
    if odd:
        return "it has a relocation of a kind the build does not apply (%s)" % _line(odd[0])[:40]
    out = [r["offset"] for r in module.relocs if not 0 <= r["offset"] <= size - 8]
    if out:
        return "a relocation of it points outside the module (at +%#x of %#x bytes)" % (out[0], size)
    return ""


def module_files(mod_path):
    """(the modules, the replaced game modules) among a mod's exefs files, by name"""
    d = os.path.join(mod_path, "exefs")
    try:
        names = sorted(os.listdir(d))
    except OSError:
        return [], []
    files = [n for n in names if os.path.isfile(os.path.join(d, n))]
    return [n for n in files if n.lower() in NAMES], [n for n in files if n.lower() in REPLACED]


def host_svcs(path=HOST_SVC):
    """The system calls host/hos_svc.c's a64_svc answers (its `case 0x..:` labels); any other stops the game"""
    src = open(path, encoding="utf-8", errors="replace").read()
    start = src.find("void a64_svc(Ctx")
    if start < 0:
        raise SystemExit("exefs modules: host/hos_svc.c has no a64_svc")
    return {int(n, 16) for n in re.findall(r"^\s*case 0x([0-9A-Fa-f]+):", src[start:], re.M)}


def svcs_of(module):
    """The system calls in a module's code: SVC #imm words of its .text"""
    lo, hi = module.code_range()
    words = struct.unpack_from("<%dI" % ((hi - lo) // 4), module.image, lo)
    return {(w >> 5) & 0xFFFF for w in words if (w & 0xFFE0001F) == 0xD4000001}


def code_constants(module):
    """The 32-bit constants a module's code builds with MOVZ + MOVK (lsl 16) on one register, 32- or 64-bit forms, and
    adds to another register within the next four instructions (ADD Xd, Xn, Xm): an offset from an address"""
    lo, hi = module.code_range()
    words = struct.unpack_from("<%dI" % ((hi - lo) // 4), module.image, lo)
    out = set()
    for i, (w, w2) in enumerate(zip(words, words[1:])):
        if (w & 0x7FE00000) == 0x52800000 and (w2 & 0x7FE00000) == 0x72A00000 and (w & 31) == (w2 & 31):
            r = w & 31
            for w3 in words[i + 2:i + 6]:
                if (w3 & 0xFF20FC00) == 0x8B000000 and r in ((w3 >> 16) & 31, (w3 >> 5) & 31) and ((w3 >> 16) & 31) != ((w3 >> 5) & 31):
                    out.add(((w >> 5) & 0xFFFF) | (((w2 >> 5) & 0xFFFF) << 16))
                    break
                if (w3 & 0x7F800000) == 0x52800000 and (w3 & 31) == r:   # (the register is set again: another constant)
                    break
    return out


def classify(module, have_svcs, defined):
    """(kind, note) of a loaded module: module, or unsupported with why. defined(name): whether a module of the game
    defines the symbol or host/ has it (asked only for the module's imports)"""
    bad = malformed(module)
    if bad:
        return "unsupported", bad
    used = svcs_of(module)
    writers = sorted(used & set(CODE_WRITERS))
    if writers:
        return "unsupported", "it changes the game's code while the game runs (%s): not possible in a translated game" % CODE_WRITERS[writers[0]]
    missing = sorted(used - have_svcs)
    if missing:
        return "unsupported", "it uses system call%s %s, which the game's host does not have" % (
            "" if len(missing) == 1 else "s", ", ".join("%#x" % n for n in missing))
    own = {s["name"] for s in module.symbols if s["defined"] and s["name"]}
    lost = sorted(s["name"] for s in module.symbols
                  if not s["defined"] and s["name"] and s["bind"] != "weak" and s["name"] not in own and not defined(s["name"]))
    if lost:
        return "unsupported", "it imports %d symbol%s the game does not have (%s)" % (
            len(lost), "" if len(lost) == 1 else "s", _line(lost[0])[:80])
    return "module", ""


def collect(exefs, game, work=None, log=print, user=None, mods=None):
    """The module files of the mods, each classified: [{mod, file, hash, sha1, kind, note, on, copy}] in the list's order.
    work: the supported ones are copied to <work>/exefs_modules/<copy> (the lift reads them there: a moved game folder
    then changes nothing the lift sees). user, mods: as exefs_patches.collect has them; the mods, their order, switches
    and acceptance are exefs_patches.mods_in_order's, so modules and patch files follow one list and one rule. A module
    of a mod whose code the player has not accepted (or has changed since) is "unaccepted", whatever its switch, and its
    file is not even read as a module"""
    import kit  # noqa: F401  (a64-kit on the path)
    import nso2  # noqa: F401  (DT_RELR)
    import nso
    said = []   # (which list, and why: as exefs_patches.collect says it, when a mod has module files)
    mods, asks = exefs_patches.mods_in_order(game, user, mods, said)
    found = [(name, path, on, f, f.lower() in REPLACED) for name, path, on in mods for part in module_files(path) for f in part]
    if not found:
        return []
    for line in said:
        log(line)
    have = host_svcs()
    names = []   # (the game's exports and host/'s functions: read once, and only for a module that imports something)

    def defined(sym):
        if not names:
            import standalone
            got = {s["name"] for m in nso.load_exefs(exefs) for s in m.symbols if s["defined"] and s["name"]}
            names.append(got | {n[4:] for n in standalone.implemented()})
        return sym in names[0]

    out = []
    for name, path, on, f, replaced in found:
        src = os.path.join(path, "exefs", f)
        raw = open(src, "rb").read()
        if name in asks and not replaced:
            kind, note = "unaccepted", asks[name]
        elif not on:
            kind, note = "off", ""
        elif replaced:
            kind, note = "unsupported", "it replaces the game's %s module: not possible in a translated game" % f.lower()
        elif header_refusal(raw):
            kind, note = "unsupported", header_refusal(raw)
        else:
            try:
                kind, note = classify(nso.Nso(src), have, defined)
            except Exception as e:   # (a file from anywhere: whatever its bytes do to the loader, it is left out, not the build stopped)
                kind, note = "unsupported", "not a code module this build reads (%s)" % (
                    _line(str(e).replace(src, f))[:80] or type(e).__name__)
        entry = {"mod": name, "file": f, "hash": "%08x" % exefs_patches.fnv32(raw), "kind": kind, "note": note, "on": on,
                 "sha1": hashlib.sha1(raw, usedforsecurity=False).hexdigest(), "copy": ""}
        if kind == "module":
            entry["copy"] = "%d.%s" % (sum(e["kind"] == "module" for e in out) + 1, f.lower())
        out.append(entry)
        log("exefs: %-11s %s/exefs/%s%s" % (kind, name, f, (" (%s)" % note) if note else (" (%d bytes)" % len(raw))))
    if work:
        d = os.path.join(work, "exefs_modules")
        shutil.rmtree(d, ignore_errors=True)
        if any(e["copy"] for e in out):
            os.makedirs(d)
            for name, path, on, f, replaced in found:
                e = next(e for e in out if e["mod"] == name and e["file"] == f)
                if e["copy"]:
                    shutil.copyfile(os.path.join(path, "exefs", f), os.path.join(d, e["copy"]))
    return out


def load(path=None, log=print):
    """nx2/image.py, after the game's modules: the modules the JSON at path (or $OOT_EXEFS_MODULES) names, as nso.Nso,
    in its order; each has .mod (its mod's name) and a name of its own ("mod1.subsdk7": two mods may ship one file name)"""
    path = path or os.environ.get(ENV)
    if not path:
        return []
    import nso
    out = []
    for e in json.load(open(path, encoding="utf-8")):
        if e["kind"] != "module":
            continue
        src = os.path.join(os.path.dirname(os.path.abspath(path)), "exefs_modules", e["copy"])
        with open(src, "rb") as f:
            if hashlib.sha1(f.read(), usedforsecurity=False).hexdigest() != e["sha1"]:
                raise SystemExit("exefs: %s/exefs/%s is not the file the build listed" % (e["mod"], e["file"]))
        m = nso.Nso(src)
        m.name = "mod" + e["copy"]
        m.mod = e["mod"]
        out.append(m)
        log("exefs: module %s/exefs/%s is built in as %s" % (e["mod"], e["file"], m.name))
    return out


def entries(img, log=print):
    """Extra function entries for the lift: main + each constant a mod's module builds, where that is a code address of
    main (EdenImage, after its own entries)"""
    main = next((m for m in img.modules if m.name == "main"), None)
    if main is None:
        return set()
    lo, hi = main.code_range()
    new = set()
    for m in img.modules:
        if not getattr(m, "mod", None):
            continue
        mine = {main.base + v for v in code_constants(m) if not v & 3 and lo <= v < hi} - img.entries - new
        if mine:
            log("exefs: %s reaches %d code address%s of main the lift did not have as entries" % (
                m.name, len(mine), "" if len(mine) == 1 else "es"))
        new |= mine
    return new


def main_cli():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--exefs", required=True)
    p.add_argument("--game", required=True, help="the game folder (its mods folder; mods.json when the game is started by itself)")
    p.add_argument("--user", help="the user folder the game is started with (the launcher's --user): where mods.json is")
    p.add_argument("--mods", help="the mods.json to read the order, the switches and the acceptance from (ahead of --user)")
    p.add_argument("--work", help="where the supported modules are copied and exefs_modules.json is written")
    a = p.parse_args()
    files = collect(a.exefs, a.game, a.work, user=a.user, mods=a.mods)
    if a.work:
        with open(os.path.join(a.work, "exefs_modules.json"), "w", encoding="utf-8") as o:   # (as nx2/make_game.py writes it)
            json.dump([f for f in files if f["kind"] == "module"], o)


if __name__ == "__main__":
    main_cli()
