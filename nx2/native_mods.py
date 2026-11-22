"""(longshot) Native source mods, the build's half (Modding API spec 8.6, plan M11; assets/modding/docs/native.md): a manifest mod
with a native/ folder of C or C++ sources and "native": {"entry", "std"} in its mod.json, compiled on the player's PC by the
compiler that builds the game, for the same target, into a shared library of its own beside the game. It is never linked into
the game: changing a native mod compiles that mod again (seconds), and nothing of the game.

Such a mod runs as the player, so it is taken only as the player accepted it: its code hash (host/mods.c manifest_code_hash,
nx2/mod_sites.py code_hash: its native/ files and its sites.toml) is the one mods-trust.json's "accepted" keeps for it, and it holds
the permission native.

At the build (nx2/make_game.py, once the game folder holds the new game): collect() finds the folders with mod.json and
native/ under the mods folder, and the packages (.lsmod, .zip with mod.json at their root) with native/ entries, in the
list's order, and says which are taken; a package's native/ files, its sites.toml and its mod.json are extracted first, with
the checks of extract(), into the build's work folder (<work>/native/packages/<owner>__<name>), whose code hash is then the
one a folder of the same files has: what host/mods.c's package_code_hash makes of the archive itself, so a mod accepted as
a folder is accepted packed. A folder wins over a package of its id (host/mods.c merge_ids); two packages of one id are
both left out (which one the game takes is not the build's to guess). build() compiles each taken one, each source
file of native/ (.c, .cc, .cpp, .cxx) into an object in the work folder and those into <game>/mods_native/<owner>__<name>.so
(.dll on Windows), with

  - the game's compiler (toolchain.find: llvm-mingw's clang for Windows, the build's clang otherwise), its target and its CPU
    level (host_cpu.host_march, -ffp-contract=off as the host's), -O2, -fPIC, -fvisibility=hidden: the library exports its
    entry, lsn_mod_main, and nothing else;
  - one include path, host/modapi/native/ (longshot_native.h), and the mod's own native/ folder; nothing else is linked but the C
    and C++ runtimes (static on Windows; libstdc++ static on Linux), and an undefined symbol fails the link;
  - the language standard of mod.json ("c11", "c17", "c23" for C; "c++17", "c++20", "c++23" for C++; the other language's
    files get c17 or c++20).

One mod that does not compile is left out, alone: the build goes on, and its line says "failed" with the compiler's first
error lines, which the Mods tab and the log show. A library already built from the same code with the same command is kept
(its key: the code hash and the command), so a build with no native change compiles nothing. What happened is written to
native_mods.txt in the game folder (write_list), which the game reads (host/modapi/native.c): a line a mod, its id, its code
hash, built, failed or left (not taken), the library's path relative to the list, and a note.

  python -I nx2/native_mods.py <mod folder or package> [--out <folder>]   (a mod compiled as the build compiles it, here)
"""
import hashlib
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import unicodedata
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
for p in (HERE, os.path.join(ROOT, "third_party", "a64-kit", "tools")):
    if p not in sys.path:
        sys.path.insert(0, p)
import mod_sites  # noqa: E402

PERMISSION = "native"
FOLDER = mod_sites.NATIVE
OUT_FOLDER = "mods_native"
LIST_NAME = "native_mods.txt"
LIST_HEADER = "# native_mods.txt "
LIST_FORMAT = 1
HEADER_DIR = os.path.join(ROOT, "host", "modapi", "native")   # (longshot_native.h, the host's copy: host/modapi/native_core.h includes it)
C_EXT = (".c",)
CXX_EXT = (".cc", ".cpp", ".cxx")
C_STD = ("c11", "c17", "c23")
CXX_STD = ("c++17", "c++20", "c++23")
COMPILE_TIMEOUT = 300
ERROR_LINES = 4   # (the compiler's first error lines kept for the Mods tab)
NOTE_MAX = 900


class NativeError(ValueError):
    """A native mod's manifest field or folder that the build cannot take: the message says what"""


# ---- packed native mods (.lsmod, .zip) ----

PACKAGE_EXT = (".lsmod", ".zip")
PACKAGES = "packages"   # (<work>/native/packages/<owner>__<name>: a package's extracted code)
EMULATOR_PARTS = ("romfs", "exefs", "cheats")
_BAD_CHARS = set('<>"|?*:\\')
_DEVICES = {"con", "prn", "aux", "nul", "conin$", "conout$"} | {"com%d" % i for i in range(10)} | {"lpt%d" % i for i in range(10)}


def _package_name_ok(name):
    """An archive entry's name as host/mod_archive.c takes one (the parts that matter for extracting it here): relative, '/'
    between parts, no part empty, '.', '..', ending in a dot or a space, a Windows device name, or holding a control
    character or one Windows refuses; no combining mark (a name in another normal form)"""
    if not name or name.startswith("/") or len(name.encode("utf-8")) > 1024:
        return False
    for part in name.rstrip("/").split("/"):
        if part in ("", ".", "..") or part[-1] in ". " or len(part.encode("utf-8")) > 255:
            return False
        if any(ord(c) < 0x20 or ord(c) == 0x7F or c in _BAD_CHARS for c in part):
            return False
        if part.split(".")[0].lower() in _DEVICES or any(unicodedata.combining(c) for c in part):
            return False
    return True


def package_entries(path):
    """(mod.json's bytes, [(name, ZipInfo)] of its native/ entries and its root sites.toml) of a package, every entry's name
    checked (NativeError naming the first that is not one the game takes), no link, no encryption, stored or deflated only,
    no two names one when case is folded. None when it is not a package (not a zip, no mod.json at its root)"""
    try:
        z = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile, ValueError):
        return None
    with z:
        infos = z.infolist()
        names = {}
        for i in infos:
            if not (i.flag_bits & 0x800) and not i.filename.isascii():
                raise NativeError("its package has a name that is not UTF-8 (%r)" % i.filename)
            if not _package_name_ok(i.filename):
                raise NativeError("its package has a name the game refuses (%r)" % i.filename)
            folded = i.filename.rstrip("/").casefold()
            if folded in names:
                raise NativeError("its package has two names that are one when case is folded (%r, %r)" % (names[folded], i.filename))
            names[folded] = i.filename
            mode = i.external_attr >> 16
            if i.flag_bits & 1 or i.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                raise NativeError("its package has an entry that is encrypted or compressed another way (%r)" % i.filename)
            kind = stat.S_IFMT(mode)   # (host/mod_archive.c's rule: no file type at all is a file; else a file or a folder)
            if kind and not (kind == stat.S_IFREG or (kind == stat.S_IFDIR and i.is_dir())):
                raise NativeError("its package has a link or a special file (%r)" % i.filename)
        try:
            man = z.getinfo("mod.json")
        except KeyError:
            return None
        if man.is_dir() or man.file_size >= mod_sites.MANIFEST_MAX:
            return None
        manifest = z.read(man)
        code = [(i.filename, i) for i in infos
                if i.filename.startswith(FOLDER + "/") or (i.filename == mod_sites.TABLE and not i.is_dir())]
        return manifest, code


def _skipped(name):
    """A name with a part starting with '.' (an editor's file): not the mod's code, never extracted (code_files skips it)"""
    return any(p.startswith(".") for p in name.rstrip("/").split("/"))


def extract(path, dest):
    """A package's code into dest, made anew: mod.json, sites.toml, and native/'s folders and files but those code_files skips
    (a part starting with '.'), each at most CODE_FILE_MAX (sites.toml TABLE_MAX). dest's code hash is then the package's
    (host/mods.c package_code_hash). NativeError when the package cannot be taken (package_entries' checks, a file too
    large, or not a package)"""
    got = package_entries(path)
    if got is None:
        raise NativeError("it is not a package the game reads (no mod.json at its root)")
    manifest, code = got
    if os.path.isdir(dest):
        shutil.rmtree(dest)
    os.makedirs(dest)
    with open(os.path.join(dest, "mod.json"), "wb") as o:
        o.write(manifest)
    with zipfile.ZipFile(path) as z:
        for name, info in code:
            if _skipped(name):
                continue
            target = os.path.join(dest, *name.rstrip("/").split("/"))
            if info.is_dir():
                os.makedirs(target, exist_ok=True)
                continue
            cap = mod_sites.TABLE_MAX if name == mod_sites.TABLE else mod_sites.CODE_FILE_MAX + 1
            if info.file_size >= cap:
                raise NativeError("its package's %s is too large (%d bytes)" % (name, info.file_size))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with z.open(info) as src, open(target, "xb") as o:   # ("x": a name made twice is refused, never written over)
                left = cap
                while True:
                    chunk = src.read(1 << 16)
                    if not chunk:
                        break
                    left -= len(chunk)
                    if left <= 0:
                        raise NativeError("its package's %s unpacks to more than it says" % name)
                    o.write(chunk)
    return dest


def find_packages(root):
    """[(rel, path)] of the package files under root a manifest mod may be (.lsmod, .zip), as host/mods.c find_mods walks: up
    to four folders deep, names starting with '.', '-' or '_' left out, nothing looked at below a folder that is a mod (it
    has mod.json, romfs, exefs or cheats)"""
    out = []

    def walk(d, rel, depth):
        if depth > 0 and any(os.path.exists(os.path.join(d, n)) for n in ("mod.json",) + EMULATOR_PARTS):
            return
        if depth >= 4:
            return
        try:
            names = sorted(os.listdir(d))
        except OSError:
            return
        for n in names:
            if n.startswith((".", "-", "_")):
                continue
            full, sub = os.path.join(d, n), rel + "/" + n if rel else n
            if os.path.isdir(full):
                walk(full, sub, depth + 1)
            elif n.lower().endswith(PACKAGE_EXT) and os.path.isfile(full):
                out.append((sub, full))

    if os.path.isdir(root):
        walk(root, "", 0)
    return out


def packed(root, log=print):
    """[(rel, path, id, permissions, why)] of the packages under root with native/ entries: why "" for one to take, else what
    keeps it out (its names, two packages of one id)"""
    found = []
    for rel, path in find_packages(root):
        try:
            got = package_entries(path)
        except NativeError as e:
            found.append((rel, path, None, [], str(e)))
            continue
        if got is None or not any(n.startswith(FOLDER + "/") and not i.is_dir() for n, i in got[1]):
            continue
        try:
            doc = json.loads(got[0].decode("utf-8"))
        except (UnicodeDecodeError, ValueError):
            continue
        if not isinstance(doc, dict) or not isinstance(doc.get("id"), str):
            continue
        if not mod_sites.mod_id_valid(doc["id"]):   # (the game refuses it; its row would break native_mods.txt's lines)
            log("native mods: %s: left out: its id is not one the game takes (owner/name, a-z, 0-9 and - _ .)" % rel)
            continue
        perms = doc.get("permissions", [])
        perms = [p for p in perms if isinstance(p, str)] if isinstance(perms, list) else []
        found.append((rel, path, doc["id"], perms, ""))
    ids = [f[2] for f in found if f[2]]
    out, seen = [], set()
    for rel, path, ident, perms, why in found:
        if not ident:
            log("native mods: %s: left out: %s" % (rel, why))
            continue
        if ident in seen:   # (one row an id: the first package's, which says why)
            log("native mods: %s: left out: another package of %s holds native code too" % (rel, ident))
            continue
        seen.add(ident)
        if ids.count(ident) > 1:
            why = "two packages of this id hold native code: keep one in the mods folder"
        out.append((rel, path, ident, perms, why))
    return out


def _windows():
    import toolchain
    return toolchain.windows()


def lib_name(mod_id):
    """The library's file name: the id with "/" as "__" (ids are lower-case letters, digits, '-', '_' and one '/')"""
    return re.sub(r"[^a-z0-9_-]", "_", mod_id.replace("/", "__")) + (".dll" if _windows() else ".so")


def read_manifest(path):
    """{"entry", "std"} of the mod.json's "native" field, checked; NativeError naming what is wrong"""
    try:
        with open(os.path.join(path, "mod.json"), "rb") as f:
            doc = json.loads(f.read(mod_sites.MANIFEST_MAX).decode("utf-8"))
    except (OSError, ValueError, UnicodeDecodeError) as e:
        raise NativeError("its mod.json cannot be read (%s)" % e) from None
    nat = doc.get("native") if isinstance(doc, dict) else None
    if not isinstance(nat, dict):
        raise NativeError('its mod.json has no "native": {"entry": "...", "std": "..."}')
    unknown = set(nat) - {"entry", "std"}
    if unknown:
        raise NativeError('"native" has unknown key%s %s (entry, std)' % ("s" * (len(unknown) > 1), ", ".join(sorted(unknown))))
    entry, std = nat.get("entry"), nat.get("std", "c17")
    if not isinstance(entry, str) or not entry or entry.startswith("/") or "\\" in entry or ".." in entry.split("/"):
        raise NativeError('"native" "entry" is a source file\'s path inside native/ ("main.c")')
    if not entry.lower().endswith(C_EXT + CXX_EXT):
        raise NativeError('"native" "entry" is a C or C++ source (%s)' % ", ".join(C_EXT + CXX_EXT))
    if not os.path.isfile(os.path.join(path, FOLDER, *entry.split("/"))):
        raise NativeError('"native" "entry" %s is not a file of native/' % entry)
    if std not in C_STD + CXX_STD:
        raise NativeError('"native" "std" is one of %s' % ", ".join(C_STD + CXX_STD))
    is_cxx = entry.lower().endswith(CXX_EXT)
    if is_cxx != (std in CXX_STD):
        raise NativeError('"native" "std" %s is not %s\'s language' % (std, entry))
    return {"entry": entry, "std": std}


def sources(path):
    """The native/ folder's C and C++ sources, '/'-separated under it, in the order of their bytes (mod_sites.code_files'
    rules: no name with a leading '.')"""
    files = mod_sites.code_files(path) or []
    pre = FOLDER + "/"
    return [f[len(pre):] for f in files if f.startswith(pre) and f.lower().endswith(C_EXT + CXX_EXT)]


def collect(game, user=None, mods=None, log=print, work=None):
    """The mods with native/, folders and packages, in mods.json's order (those it does not name after, by their ids): [{id,
    path, hash, take, why, native, package}]. take: it holds native, its "native" field is right, and it is accepted as it is
    now (its hash is its "accepted" in the trust file, exefs_patches.read_trust: never mods.json's). On or off, as for code
    mods: the build takes every accepted mod (a library nobody turns on is not loaded). A package's path is its extracted code's folder under work (<work>/native/packages; a
    temporary folder's when work is None), package the package's own path"""
    import exefs_patches
    root = exefs_patches.mods_root(game)
    found = [f + (None,) for f in mod_sites.find(root, has=lambda d: os.path.isdir(os.path.join(d, FOLDER)))]
    packs = packed(root, log)
    if packs:   # (a folder of the id wins over its packages: host/mods.c merge_ids)
        folders = {f[2] for f in mod_sites.find(root, has=lambda d: True)}
        if work is None:
            import tempfile
            work = tempfile.mkdtemp(prefix="native_mods_")
        for rel, path, ident, perms, why in packs:
            if ident in folders:
                log("native mods: %s: not built: a folder of the id %s is the mod (a folder wins over a package)" % (rel, ident))
                continue
            dest = os.path.join(work, FOLDER, PACKAGES, re.sub(r"[^a-z0-9_-]", "_", ident.replace("/", "__")))
            try:   # (extracted even when left out, so its line has its hash: the game's Mods tab then shows the why)
                extract(path, dest)
            except (NativeError, OSError, zipfile.BadZipFile) as e:
                why, dest = "its package cannot be unpacked: %s" % e, None
            found.append((rel, dest or path, ident, perms, (path, why, dest is not None)))
    if not found:
        return []
    listed = exefs_patches.list_file(game, user, None, lambda *_: None, mods)
    try:
        entries = exefs_patches.read_entries(listed) if listed and os.path.isfile(listed) else []
    except (OSError, ValueError) as e:
        log("native mods: %s cannot be read (%s): no native mod is built" % (listed, e))
        entries = None
    order = {}
    for i, (ident, on, _) in enumerate(entries or []):   # (mods.json's "accepted" is no acceptance: the trust file's is)
        order.setdefault(ident, (i, on))
    trusted, bad = exefs_patches.read_trust(listed, log, game) if entries is not None else ({}, False)
    out = []
    for rel, path, ident, perms, pack in sorted(found, key=lambda f: (order.get(f[2], (len(order),))[0], f[2])):
        acc = trusted.get(ident)
        broken = pack[1] if pack else ""
        h = mod_sites.code_hash(path) if not pack or pack[2] else None
        m = {"id": ident, "path": path, "hash": h or "", "take": False, "why": broken, "native": None,
             "package": pack[0] if pack else None}
        if not broken:
            try:
                m["native"] = read_manifest(path)
            except NativeError as e:
                m["why"] = str(e)
        if m["why"]:
            pass
        elif entries is None:
            m["why"] = "mods.json cannot be read"
        elif bad:
            m["why"] = "mods-trust.json is not a list"
        elif PERMISSION not in perms:
            m["why"] = "its mod.json does not ask for the permission native, which native code needs"
        elif h == "unnamed":   # (host/mods.c: never accepted, so never built)
            m["why"] = "a name in its native/ folder is not UTF-8 text or holds a tab or a line break"
        elif not h or not h.startswith("sha256:"):
            m["why"] = "its native files cannot be read, or are too many or too large, or its native/ folder has none"
        elif acc != h:
            m["why"] = ("not accepted yet: its code changed since it was accepted, and the Mods tab asks again" if acc else
                        "not accepted yet: the Mods tab asks first")
        else:
            m["take"] = True
        out.append(m)
        log("native mods: %s: %s" % (ident, "taken (%s)" % h if m["take"] else "left out: " + m["why"]))
    return out


# ---- the compiler ----

def compiler():
    """{cc, cxx, target, cpu, link, windows}: the game's compiler for the game's target, as nx2/build.py chooses it"""
    import toolchain
    import host_cpu
    target = list(toolchain.native_target())
    if not toolchain.windows() and os.environ.get("LONGSHOT_SYSROOT"):
        target.append("--sysroot=" + os.environ["LONGSHOT_SYSROOT"])
    march = os.environ.get("RX_MARCH") or host_cpu.host_march()
    return {"cc": toolchain.need(toolchain.find("clang")), "cxx": toolchain.need(toolchain.find("clang++")),
            "target": target, "cpu": ["-march=" + march, "-ffp-contract=off"], "windows": toolchain.windows(),
            "mingw": bool(toolchain.mingw())}


def commands(path, native, cc, objdir, lib):
    """[(source, object, command)] and the link's command for the mod at path, into lib"""
    files = sources(path)
    any_cxx = any(f.lower().endswith(CXX_EXT) for f in files)
    std = native["std"]
    c_std = std if std in C_STD else "c17"
    cxx_std = std if std in CXX_STD else "c++20"
    base = cc["target"] + cc["cpu"] + ["-O2", "-g0", "-fvisibility=hidden", "-fno-common", "-I" + HEADER_DIR,
                                       "-I" + os.path.join(path, FOLDER), "-DLONGSHOT_NATIVE_MOD=1"]
    if not cc["windows"]:
        base.append("-fPIC")
    out = []
    for f in files:
        is_cxx = f.lower().endswith(CXX_EXT)
        obj = os.path.join(objdir, re.sub(r"[^A-Za-z0-9_.-]", "_", f) + ".o")
        cmd = [cc["cxx"] if is_cxx else cc["cc"]] + base + ["-std=" + (cxx_std if is_cxx else c_std), "-c",
                                                           os.path.join(path, FOLDER, *f.split("/")), "-o", obj]
        out.append((f, obj, cmd))
    link = [cc["cxx"] if any_cxx else cc["cc"]] + cc["target"] + ["-shared", "-fuse-ld=lld", "-o", lib]
    if cc["windows"]:
        link += ["-static"]   # (the C and C++ runtimes inside the library: no toolchain DLL beside the game)
    else:
        link += ["-Wl,-z,defs", "-Wl,--gc-sections"] + (["-static-libstdc++", "-static-libgcc"] if any_cxx else [])
    link += [o for _, o, _ in out]
    return out, link


def first_errors(text):
    """The compiler's first error lines, one line of the note: tabs and line breaks as spaces"""
    lines = [l.strip() for l in text.splitlines() if l.strip()]
    errs = [l for l in lines if re.search(r"\berror\b", l)] or lines
    note = " | ".join(errs[:ERROR_LINES])
    note = re.sub(r"[\t\r\n]", " ", note)
    return note[:NOTE_MAX] + ("..." if len(note) > NOTE_MAX else "")


def _run(cmd):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=COMPILE_TIMEOUT)
    except subprocess.TimeoutExpired:
        return 1, "error: the compiler ran past %d s" % COMPILE_TIMEOUT
    except OSError as e:
        return 1, "error: the compiler cannot be run: %s" % e
    return r.returncode, (r.stderr or "") + (r.stdout or "")


def build_one(m, cc, out_dir, work_dir, log=print):
    """One taken mod compiled into out_dir: (state, library path, note): "built" or "failed". A library made from the same
    code with the same commands (its .key beside it) is kept"""
    os.makedirs(out_dir, exist_ok=True)
    lib = os.path.join(out_dir, lib_name(m["id"]))
    objdir = os.path.join(work_dir, lib_name(m["id"]) + ".obj")
    files = sources(m["path"])
    if not files:
        return "failed", lib, "error: native/ has no C or C++ source (%s)" % ", ".join(C_EXT + CXX_EXT)
    compiles, link = commands(m["path"], m["native"], cc, objdir, lib + ".new")
    key = hashlib.sha1(json.dumps([m["hash"], [c for _, _, c in compiles], link], sort_keys=True).encode("utf-8"),
                       usedforsecurity=False).hexdigest()
    key_path = lib + ".key"
    try:
        with open(key_path, encoding="utf-8") as f:
            if f.read().strip() == key and os.path.isfile(lib):
                log("native mods: %s: built already (%s)" % (m["id"], os.path.basename(lib)))
                return "built", lib, "built before from the same code"
    except OSError:
        pass
    if os.path.isdir(objdir):
        shutil.rmtree(objdir, ignore_errors=True)
    os.makedirs(objdir, exist_ok=True)
    for f, _, cmd in compiles:
        code, text = _run(cmd)
        if code:
            note = first_errors(text)
            log("native mods: %s: left out: %s does not compile: %s" % (m["id"], f, note))
            return "failed", lib, "%s: %s" % (f, note)
    code, text = _run(link)
    if code:
        note = first_errors(text)
        log("native mods: %s: left out: its library does not link: %s" % (m["id"], note))
        return "failed", lib, "link: " + note
    os.replace(lib + ".new", lib)
    with open(key_path, "w", encoding="utf-8") as f:
        f.write(key + "\n")
    log("native mods: %s: built %s (%d source%s)" % (m["id"], os.path.basename(lib), len(files), "s" * (len(files) != 1)))
    return "built", lib, ""


def list_line(mod_id, mod_hash, state, lib_rel, note):
    return "\t".join([mod_id, mod_hash or "-", state, lib_rel or "-", re.sub(r"[\t\r\n]", " ", note or "")])


def write_list(rows, path):
    """native_mods.txt: the first line names the format; then a line a mod (rows: (id, hash, state, library relative to the
    list's folder with '/', note)). No rows: no list"""
    if not rows:
        if os.path.exists(path):
            os.remove(path)
        return
    lines = ["%s%d: the native mods this game folder has (nx2/native_mods.py): mod, hash, state, library, note"
             % (LIST_HEADER, LIST_FORMAT)]
    lines += [list_line(*r) for r in rows if mod_sites.row_ok(r[0], r[1])]   # (a row that would break the lines: left out)
    with open(path, "w", encoding="utf-8", newline="\n") as o:
        o.write("\n".join(lines) + "\n")


def build(game, game_dir, work, user=None, mods=None, log=print, cc=None):
    """(nx2/make_game.py) Every taken native mod compiled into <game_dir>/mods_native, each on its own: one that fails is
    left out, and the rest go on. native_mods.txt written into game (its libraries' paths relative to it); none found: no
    list, and the libraries of mods no longer there removed. Returns the rows written"""
    found = collect(game, user=user, mods=mods, log=log, work=work)
    out_dir = os.path.join(game_dir, OUT_FOLDER)
    rows, keep = [], set()
    if any(m["take"] for m in found):
        try:
            cc = cc or compiler()
        except SystemExit as e:   # (no compiler: every native mod is left out, the game is built)
            cc, why = None, str(e)
        for m in found:
            if not m["take"]:
                rows.append((m["id"], m["hash"], "left", None, m["why"]))
                continue
            if cc is None:
                rows.append((m["id"], m["hash"], "failed", None, "the compiler is not found: " + why))
                continue
            state, lib, note = build_one(m, cc, out_dir, os.path.join(work, "native"), log)
            keep.add(os.path.basename(lib))
            rel = os.path.relpath(lib, game).replace(os.sep, "/")
            rows.append((m["id"], m["hash"], state, rel if state == "built" else None, note))
    else:
        rows = [(m["id"], m["hash"], "left", None, m["why"]) for m in found]
    if os.path.isdir(out_dir):   # (a mod taken out, or renamed: its library goes)
        for n in os.listdir(out_dir):
            stem = n[:-4] if n.endswith(".key") else n
            if stem not in keep:
                try:
                    os.remove(os.path.join(out_dir, n))
                except OSError:
                    pass
    write_list(rows, os.path.join(game, LIST_NAME))
    return rows


def main(argv=None):
    """python -I nx2/native_mods.py <mod folder or package> [--out <folder>]: the mod's native/ compiled as the build compiles
    it (its acceptance and permission are the game's to check), the library in --out (a package's code extracted there)"""
    import argparse
    p = argparse.ArgumentParser(description=main.__doc__)
    p.add_argument("mod")
    p.add_argument("--out", default=None)
    a = p.parse_args(argv)
    path = os.path.abspath(a.mod)
    out = os.path.abspath(a.out or os.path.join(path if os.path.isdir(path) else os.path.dirname(path), "build"))
    try:
        if os.path.isfile(path):
            path = extract(path, os.path.join(out, "src"))
        native = read_manifest(path)
    except NativeError as e:
        print("%s: %s" % (path, e))
        return 1
    with open(os.path.join(path, "mod.json"), "rb") as f:
        ident = json.loads(f.read().decode("utf-8")).get("id", "local/mod")
    m = {"id": ident, "path": path, "hash": mod_sites.code_hash(path) or "", "native": native}
    state, lib, note = build_one(m, compiler(), out, os.path.join(out, "obj"))
    print("%s: %s %s%s" % (ident, state, lib, (": " + note) if note else ""))
    return 0 if state == "built" else 1


if __name__ == "__main__":
    sys.exit(main())
